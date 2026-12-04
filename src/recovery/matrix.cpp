// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "log.hpp"
#include "reader.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace marketreplay::cli {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

struct Trial {
    fs::path path;
    Trial() {
        auto pattern = (fs::temp_directory_path() / "mr-trial-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("cannot create trial directory");
        path = pattern;
    }
    ~Trial() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

std::vector<std::string> split(const std::string& text) {
    std::vector<std::string> parts;
    std::istringstream stream(text);
    for (std::string part; std::getline(stream, part, ',');) {
        if (part.empty() || std::find(parts.begin(), parts.end(), part) != parts.end())
            throw std::invalid_argument("empty or duplicate matrix selector");
        parts.push_back(part);
    }
    if (parts.empty() || text.back() == ',') throw std::invalid_argument("invalid matrix selector");
    return parts;
}
}  // namespace

// The supervisor owns the directory and the deadline. Even a wedged verifier
// cannot reuse another case's WAL. Its writer also dies on parent exit.
Json recovery_trial(const std::string& log, Sequence at, std::string_view stage,
                    unsigned timeout_ms, FaultHook hook) {
    Trial dir;
    auto file = dir.path / "report";
    auto parent = ::getpid();
    auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    auto pid = ::fork();
    if (pid < 0) throw std::runtime_error("cannot fork verifier");
    if (!pid) {
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL) || ::getppid() != parent) ::_exit(3);
        std::istringstream input(log);
        std::ostringstream output;
        int code = 0;
        try {
            verify_recovery(input, output, (dir.path / "run").string(), at, stage, hook);
        } catch (const RecoveryMismatch& e) {
            output << Json{{"status", "mismatch"}, {"check", e.what()},
                           {"expected", e.expected}, {"actual", e.actual}}.dump();
            code = 1;
        } catch (const std::exception& e) {
            output << Json{{"status", "error"}, {"reason", e.what()}}.dump();
            code = 3;
        }
        std::ofstream report(file);
        report << output.str();
        report.close();
        ::_exit(report ? code : 3);
    }
    int status = 0;
    for (;;) {
        auto done = ::waitpid(pid, &status, WNOHANG);
        if (done == pid) break;
        if (done < 0 && errno == EINTR) continue;
        if (done < 0) throw std::runtime_error("waitpid failed");
        if (Clock::now() >= deadline) {
            ::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return {{"status", "timeout"}, {"exit_code", nullptr}, {"signal", SIGKILL}};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    if (WIFSIGNALED(status))
        return {{"status", "signal"}, {"signal", WTERMSIG(status)}, {"exit_code", nullptr}};
    std::ifstream in(file);
    auto report = Json::parse(in, nullptr, false);
    if (!report.is_object()) report = {{"status", "error"}, {"reason", "missing verifier report"}};
    report["exit_code"] = WEXITSTATUS(status);
    return report;
}

int matrix(std::istream& input, std::ostream& output, std::string positions,
           std::string phases, unsigned repeat, std::uint64_t seed, const Search& settings) {
    LogReader reader(input);
    std::string log = reader.header().dump() + '\n';
    Sequence count = 0;
    while (auto event = reader.next()) {
        count = event->seq;
        log += event->row.dump() + '\n';
    }
    if (!count || !repeat) throw std::invalid_argument("empty matrix");
    std::vector<Sequence> points;
    if (positions == "all") {
        for (Sequence i = 1; i <= count; ++i) points.push_back(i);
    } else {
        for (const auto& item : split(positions)) {
            auto n = decimal<Sequence>(item, "at");
            if (!n || n > count) throw std::invalid_argument("at outside input");
            points.push_back(n);
        }
    }
    std::vector<std::string> selected;
    if (phases == "all") {
        for (auto stage : stages) selected.emplace_back(stage);
    } else {
        selected = split(phases);
        for (const auto& stage : selected)
            if (std::find(std::begin(stages), std::end(stages), stage) == std::end(stages))
                throw std::invalid_argument("unknown stage: " + stage);
    }
    std::vector<std::pair<Sequence, std::string>> cases;
    for (auto at : points)
        for (auto& stage : selected) cases.emplace_back(at, stage);
    std::mt19937_64 rng(seed);
    std::shuffle(cases.begin(), cases.end(), rng);
    Json results = Json::array();
    std::uint64_t failures = 0, timeouts = 0;
    for (const auto& [at, stage] : cases) {
        Json attempts = Json::array();
        Json frequencies = Json::object();
        unsigned failed = 0;
        for (unsigned i = 0; i < repeat; ++i) {
            auto result = recovery_trial(log, at, stage, settings.timeout_ms, settings.hook);
            if (result["status"] == "timeout") ++timeouts;
            if (result["status"] != "match") {
                ++failed;
                auto key = result.value("check", result.at("status").get<std::string>());
                frequencies[key] = frequencies.value(key, 0u) + 1;
            }
            result.erase("recovered");  // Keep matrix size independent of book depth.
            attempts.push_back(std::move(result));
        }
        failures += failed;
        results.push_back({{"at", at}, {"stage", stage}, {"failed", failed},
                           {"failure_counts", std::move(frequencies)},
                           {"failure_rate", double(failed) / repeat}, {"runs", std::move(attempts)}});
    }
    output << Json{{"status", failures ? "failed" : "match"}, {"seed", std::to_string(seed)},
                   {"input_header", reader.header()}, {"repeat", repeat}, {"fault", settings.fault},
                   {"timeout_ms", settings.timeout_ms}, {"timeouts", timeouts},
                   {"failures", failures}, {"cases", std::move(results)}}.dump(2) << '\n';
    return failures ? 1 : 0;
}
}  // namespace marketreplay::cli
