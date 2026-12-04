// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "journal.hpp"

#include <cerrno>
#include <iostream>
#include <unistd.h>

namespace {
enum class Fault { none, interrupted, short_write, sync };
Fault fault;

void check(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}
}  // namespace

// Linker wrappers affect only this test. Inject a short write after EINTR
// and a failed sync after writing an entire (still unacknowledged) frame.
extern "C" ssize_t __real_write(int, const void*, size_t);
extern "C" int __real_fsync(int);

extern "C" ssize_t __wrap_write(int fd, const void* data, size_t count) {
    if (fault == Fault::interrupted) {
        fault = Fault::short_write;
        errno = EINTR;
        return -1;
    }
    if (fault == Fault::short_write && count > 1) {
        fault = Fault::none;
        return __real_write(fd, data, 1);
    }
    return __real_write(fd, data, count);
}

extern "C" int __wrap_fsync(int fd) {
    if (fault == Fault::sync) {
        fault = Fault::none;
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

int main() {
    using namespace marketreplay;
    using namespace marketreplay::recovery;
    auto pattern = (std::filesystem::temp_directory_path() / "mr-io-XXXXXX").string();
    if (!::mkdtemp(pattern.data())) return 1;
    const Path dir(pattern);
    try {
        const Request first{1, 1, Order{1, Side::sell, 100, 3}};
        const Request second{2, 2, Order{2, Side::buy, 100, 1}};
        {
            Writer writer(dir, Json{{"rules", Session::rules_version}, {"format", "1"},
                                    {"type", "header"}, {"session", "test"}});
            fault = Fault::interrupted;
            check(writer.deliver(first).result.remaining == 3 && fault == Fault::none, "short write");
            fault = Fault::sync;
            try {
                writer.deliver(second);
                throw std::logic_error("acknowledged a failed sync");
            } catch (const std::system_error& e) {
                check(e.code().value() == EIO, "unexpected sync error");
            }
            check(writer.checkpoint().last == 1, "applied before sync");
            try {
                writer.deliver(second);
                throw std::logic_error("continued after failed sync");
            } catch (const std::runtime_error&) {}
        }
        // The wrapper failed fsync without removing the already written bytes.
        // The restarted writer must sync them before acknowledging a retry.
        auto recovered = recover(dir);
        check(recovered.watermark == 2, "did not recover visible complete frame");
        Writer restarted(dir, std::move(recovered));
        auto retry = restarted.deliver(second);
        check(retry.replayed && retry.new_trades().empty(), "duplicate execution");
        check(restarted.checkpoint().asks.at(0).quantity == 2, "incorrect remainder");
        std::filesystem::remove(dir / "journal.wal");
        std::filesystem::remove(dir);
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
