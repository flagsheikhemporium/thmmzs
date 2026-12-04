// free signals: https://194-242-56-10.sslip.io/m/gh
#include "reader.hpp"

#include <atomic>
#include <cerrno>
#include <csignal>
#include <fstream>
#include <iostream>
#include <sched.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#ifdef COUNT_SCALAR_NEW
static std::uint64_t allocations = 0;
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t bytes) {
    ++allocations;
    return __real__Znwm(bytes);
}
#endif

namespace {
using namespace marketreplay;
using namespace marketreplay::cli;
using Ns = std::int64_t;
constexpr Ns second = 1'000'000'000;

Ns now() {
    timespec t{};
    if (clock_gettime(CLOCK_MONOTONIC, &t)) throw std::runtime_error("clock failed");
    return t.tv_sec * second + t.tv_nsec;
}

unsigned number(const Json& value, unsigned max, unsigned min = 0) {
    if (!value.is_number_unsigned() || value > max || value < min)
        throw std::invalid_argument("invalid load parameter");
    return value.get<unsigned>();
}

void pin(const Json& cpu) {
    if (cpu.is_null()) return;
    cpu_set_t mask;
    CPU_ZERO(&mask);
    CPU_SET(number(cpu, CPU_SETSIZE - 1), &mask);
    if (sched_setaffinity(0, sizeof(mask), &mask)) throw std::runtime_error("CPU affinity failed");
}

struct Input {
    Sequence seq;
    CommandId id;
    Command command;
};

struct alignas(64) Sample {
    Ns planned, entered = -1, start = -1, finish = -1, ack = -1;
    std::size_t trades = 0;
    bool rejected = false;
};

// Linux shared memory, one publisher per counter. The prefix [0, admitted)
// is readable by the worker. [0, done) is safe for the parent to acknowledge.
using Counter = std::atomic<std::size_t>;
static_assert(Counter::is_always_lock_free);
struct Shared {
    alignas(64) Counter admitted{0};
    alignas(64) Counter done{0};
    alignas(64) Counter ready{0}, stop{0};
    Ns epoch = 0;
    std::int64_t calls = -1;
    std::int64_t peak_kib = -1;
};

struct Mapping {
    std::size_t bytes;
    void* address;
    Shared* state;
    Sample* samples;

    explicit Mapping(std::size_t count) : bytes(sizeof(Shared) + count * sizeof(Sample)) {
        address = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
        if (address == MAP_FAILED) throw std::runtime_error("shared memory allocation failed");
        state = new (address) Shared{};
        samples = new (static_cast<char*>(address) + sizeof(Shared)) Sample[count]{};
    }
    Mapping(const Mapping&) = delete;
    ~Mapping() { munmap(address, bytes); }
};

Ns schedule(const Json& phases, Sample* rows, std::size_t size) {
    Ns base = 0;
    std::size_t pos = 0;
    if (!phases.is_array()) throw std::invalid_argument("expected phases");
    for (const auto& phase : phases) {
        auto count = number(phase.at("count"), size - pos, 1);
        auto rate = number(phase.at("rate"), 100'000'000, 1);
        // Always anchor to the phase boundary. Sending late must never
        // move future arrivals forward and hide the unsent backlog.
        for (unsigned i = 0; i < count; ++i) rows[pos++].planned = base + i * second / rate;
        base += count * second / rate;
    }
    if (pos != size || base > 3600 * second) throw std::invalid_argument("invalid schedule length");
    return base;
}

void worker(const std::vector<Input>& input, Mapping& memory, const Json& config, unsigned every) {
    pin(config.at("engine_cpu"));
    auto delay = number(config.at("service_us"), 100'000) * Ns{1000};
    auto& state = *memory.state;
    auto engine = make_indexed();
    for (const auto& c : input) engine->apply(c.seq, c.id, c.command);
    engine = make_indexed();
#ifdef COUNT_SCALAR_NEW
    auto before = allocations;
#endif
    state.ready.store(1, std::memory_order_release);
    for (std::size_t i = 0; i < input.size(); ++i) {
        while (state.admitted.load(std::memory_order_acquire) <= i) {
            if (state.stop.load(std::memory_order_relaxed)) break;
        }
        if (state.stop.load(std::memory_order_acquire)) break;
        const auto& c = input[i];
        auto& s = memory.samples[i];
        s.start = now() - state.epoch;
        if (delay && (every == 1 || (i + 1) % every == 0)) {
            auto until = now() + delay;
            while (now() < until) {
            }
        }
        auto receipt = engine->apply(c.seq, c.id, c.command);
        s.trades = receipt.new_trades().size();
        s.rejected = receipt.result.outcome != Outcome::accepted;
        s.finish = now() - state.epoch;
        state.done.store(i + 1, std::memory_order_release);
    }
#ifdef COUNT_SCALAR_NEW
    state.calls = allocations - before;
#endif
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line))
        if (line.starts_with("VmHWM:")) state.peak_kib = std::stoll(line.substr(6));
}

struct Child {
    pid_t pid;
    ~Child() {
        if (pid > 0) {
            kill(pid, SIGKILL);
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
    }
    bool exited() {
        int status{};
        auto rc = waitpid(pid, &status, WNOHANG);
        if (!rc || (rc < 0 && errno == EINTR)) return false;
        if (rc < 0) throw std::runtime_error("worker wait failed");
        pid = -1;
        if (!WIFEXITED(status) || WEXITSTATUS(status)) throw std::runtime_error("worker failed");
        return true;
    }
};

void drive(Child& child, Mapping& memory, const Json& config, std::size_t size, Ns cutoff,
           unsigned every) {
    pin(config.at("sender_cpu"));
    auto capacity = number(config.at("capacity"), 2'000'000, 1);
    auto spacing = number(config.at("sender_us"), 100'000) * Ns{1000};
    auto& state = *memory.state;
    auto timeout = now() + 60 * second;
    while (!state.ready.load(std::memory_order_acquire)) {
        if (child.exited() || now() >= timeout) throw std::runtime_error("worker startup failed");
        usleep(100);
    }
    std::size_t sent = 0, ack = 0;
    Ns next_send = 0, check = second / 10;
    state.epoch = now();
    while (ack < size) {
        auto done = state.done.load(std::memory_order_acquire);
        auto t = now() - state.epoch;
        if (t > cutoff) break;
        // A cumulative acknowledgement is timestamped when the driver
        // observes it, never backdated to the worker's completion time.
        while (ack < done) memory.samples[ack++].ack = t;
        if (sent < size && sent - ack < capacity && t >= next_send &&
            t >= memory.samples[sent].planned) {
            auto entered = now() - state.epoch;
            if (entered > cutoff) break;
            memory.samples[sent++].entered = entered;
            state.admitted.store(sent, std::memory_order_release);
            // 'sent' includes this admission. Space the next selected command
            // from its predecessor while continuing to observe acknowledgements.
            next_send = entered + (spacing && (every == 1 || (sent + 1) % every == 0) ? spacing : 0);
        }
        if (t >= check && child.pid > 0) {
            if (child.exited() && state.done.load(std::memory_order_acquire) != size)
                throw std::runtime_error("worker exited early");
            check = t + second / 10;
        }
    }
    state.stop.store(1, std::memory_order_release);
    timeout = now() + 5 * second;
    while (child.pid > 0 && !child.exited()) {
        if (now() >= timeout) throw std::runtime_error("worker shutdown timeout");
        usleep(100);
    }
}

// Only the collector consumes this stream. No serialization on the timed path.
void run(const char* path, const Json& config) {
    std::ifstream file(path);
    LogReader reader(file);
    std::vector<Input> input;
    while (auto event = reader.next()) {
        if (input.size() >= 2'000'000) throw std::invalid_argument("input too long");
        input.push_back({event->seq, event->id, event->command});
    }
    if (input.empty()) throw std::invalid_argument("empty load");
    const unsigned every = config.contains("delay_every")
                               ? number(config.at("delay_every"), input.size(), 1)
                               : 1;
    Mapping memory(input.size());
    auto duration = schedule(config.at("phases"), memory.samples, input.size());
    auto cutoff = duration + number(config.at("drain_ms"), 60000) * Ns{1'000'000};
    auto parent = getpid();
    Child child{fork()};
    if (child.pid < 0) throw std::runtime_error("fork failed");
    if (!child.pid) {
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent) _exit(2);
        try {
            worker(input, memory, config, every);
            _exit(0);
        } catch (const std::exception& e) {
            std::cerr << e.what() << '\n';
            _exit(1);
        }
    }
    drive(child, memory, config, input.size(), cutoff, every);
    auto& state = *memory.state;
    Json meta{{"version", MR_VERSION},
              {"build", MR_BUILD},
              {"compiler", MR_COMPILER},
              {"level_cache", bool(MR_LEVEL_CACHE)},
              {"rules", Session::rules_version},
              {"duration_ns", duration},
              {"delay_every", every},
              {"cutoff_ns", cutoff},
              {"peak_rss_kib", state.peak_kib},
              {"scalar_new", state.calls},
              {"warmup_commands", input.size()},
              {"clock", "Linux CLOCK_MONOTONIC"},
              {"ack", "observed applied prefix, volatile"}};
    std::cout << meta.dump() << '\n';
    for (std::size_t i = 0; i < input.size(); ++i) {
        const auto& s = memory.samples[i];
        // A command in service may finish during shutdown. Censor timestamps
        // beyond the observation window instead of crediting extra throughput.
        auto finished = s.finish >= 0 && s.finish <= cutoff;
        std::cout << i + 1 << ',' << s.planned << ',' << s.entered << ','
                  << (s.start <= cutoff ? s.start : -1) << ',' << (finished ? s.finish : -1) << ','
                  << s.ack << ',' << (finished ? s.trades : 0) << ',' << (finished && s.rejected)
                  << '\n';
    }
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 3) throw std::invalid_argument("run via python3 bench/load.py --help");
    run(argv[1], Json::parse(argv[2]));
    return std::cout ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
