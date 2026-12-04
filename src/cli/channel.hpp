#pragma once

#include "log.hpp"
#include "reader.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <poll.h>
#include <set>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace marketreplay::cli {
struct Disconnected : std::runtime_error {
    Disconnected() : std::runtime_error("adapter disconnected") {}
};

// One request in flight. Both directions share a deadline so a worker
// trickling bytes cannot keep a partial frame alive indefinitely.
class Channel {
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t limit = 8 * 1024 * 1024;
    int fd_;
    pid_t pid_;
    std::chrono::milliseconds timeout_;
    Deadline deadline_;

    [[noreturn]] void timeout() const {
        if (deadline_ != Deadline::max()) throw TimedOut{};
        throw AdapterTimeout{};
    }

    void ready(short events, Clock::time_point end) const {
        pollfd p{fd_, events, 0};
        for (;;) {
            auto left = std::chrono::ceil<std::chrono::milliseconds>(end - Clock::now());
            if (left.count() <= 0) timeout();
            auto rc = poll(&p, 1, static_cast<int>(left.count()));
            if (rc > 0) return;
            if (rc < 0 && errno != EINTR) throw std::runtime_error("adapter poll failed");
        }
    }

  public:
    Channel(const std::string& executable, unsigned timeout_ms, Deadline deadline)
        : timeout_(timeout_ms), deadline_(deadline) {
        int pair[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair))
            throw std::runtime_error("cannot open adapter channel");
        auto parent = getpid();
        pid_ = fork();
        if (!pid_) {
            close(pair[0]);
            if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent ||
                dup2(pair[1], STDIN_FILENO) < 0 || dup2(pair[1], STDOUT_FILENO) < 0)
                _exit(126);
            if (pair[1] > STDOUT_FILENO) close(pair[1]);
            execl(executable.c_str(), executable.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }
        close(pair[1]);
        if (pid_ < 0) {
            close(pair[0]);
            throw std::runtime_error("cannot start adapter");
        }
        fd_ = pair[0];
    }

    Channel(const Channel&) = delete;
    Channel& operator=(const Channel&) = delete;
    ~Channel() {
        close(fd_);
        if (pid_ > 0) {
            kill(pid_, SIGKILL);
            while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }

    void finish() {
        shutdown(fd_, SHUT_WR);
        auto end = std::min(deadline_, Clock::now() + timeout_);
        char c;
        ready(POLLIN, end);
        if (recv(fd_, &c, 1, MSG_DONTWAIT) != 0)
            throw std::runtime_error("unexpected trailing adapter output");
        int status = 0;
        for (;;) {
            auto rc = waitpid(pid_, &status, WNOHANG);
            if (rc == pid_) break;
            if (rc < 0 && errno != EINTR) throw std::runtime_error("adapter wait failed");
            if (Clock::now() >= end) timeout();
            usleep(1000);
        }
        pid_ = -1;
        if (!WIFEXITED(status) || WEXITSTATUS(status))
            throw std::runtime_error("unsuccessful adapter exit");
    }

    Json exchange(const Json& request, const std::function<void()>& sent = {}) const {
        auto line = request.dump() + '\n';
        if (line.size() > limit) throw std::runtime_error("adapter request too large");
        auto end = std::min(deadline_, Clock::now() + timeout_);
        for (std::size_t pos = 0; pos < line.size();) {
            ready(POLLOUT, end);
            auto n = send(fd_, line.data() + pos, line.size() - pos, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) throw Disconnected{};
            pos += n;
        }
        // A complete socket write does not establish application or persistence.
        if (sent) sent();
        line.clear();
        for (;;) {
            char buffer[16384];
            ready(POLLIN, end);
            auto n = recv(fd_, buffer, sizeof buffer, MSG_DONTWAIT);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) throw Disconnected{};
            line.append(buffer, n);
            if (line.size() > limit) throw std::runtime_error("adapter response too large");
            if (line.find('\n', line.size() - n) == std::string::npos) continue;
            if (line.find('\n') != line.size() - 1 || line.find('\0') != std::string::npos)
                throw std::runtime_error("invalid adapter framing");
            // Reject duplicate keys before a parser can overwrite an earlier
            // acknowledgement. Protocol v1 has shallow, fixed nesting.
            std::vector<std::set<std::string>> keys;
            return Json::parse(line, [&](int depth, Json::parse_event_t event, Json& value) {
                using Kind = Json::parse_event_t;
                if (depth > 16) throw std::runtime_error("adapter frame too deep");
                if (event == Kind::object_start) keys.emplace_back();
                if (event == Kind::object_end) keys.pop_back();
                if (event == Kind::key && !keys.back().insert(value.get<std::string>()).second)
                    throw std::runtime_error("duplicate adapter field");
                return true;
            });
        }
    }
};
} // namespace marketreplay::cli
