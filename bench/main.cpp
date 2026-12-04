// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "reader.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>

#ifdef COUNT_SCALAR_NEW
// GNU ld redirects calls from linked objects, not allocations inside shared
// libraries. No global allocator replacement in either production executable.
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
using Clock = std::chrono::steady_clock;
using Samples = std::vector<std::int64_t>;

std::int64_t ns(Clock::time_point start) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}

struct Input {
    Sequence seq;
    CommandId id;
    Command command;
};

struct Workload {
    std::vector<Input> commands;
    std::vector<Json> rows;
};

Workload parse(std::istream& stream) {
    LogReader reader(stream);
    Workload w;
    while (auto event = reader.next()) {
        w.commands.push_back({event->seq, event->id, event->command});
        w.rows.push_back(std::move(event->row));
    }
    if (w.commands.empty()) throw std::invalid_argument("benchmark needs at least one command");
    return w;
}

// The batch clock includes API calls and receipt destruction. Engine
// construction, teardown, formatting and per-command timers stay outside.
std::int64_t batch(const Workload& w) {
    auto engine = make_indexed();
    auto start = Clock::now();
    for (const auto& c : w.commands) engine->apply(c.seq, c.id, c.command);
    return ns(start);
}

Json measure(const std::string& bytes) {
    {
        std::istringstream warm(bytes);
        auto input = parse(warm);
        batch(input);
        auto engine = make_indexed();
        const auto& c = input.commands.front();
        auto receipt = engine->apply(c.seq, c.id, c.command);
        auto encoded = result(input.rows.front(), receipt).dump();
        if (encoded.empty()) throw std::runtime_error("empty warmup receipt");
    }
    std::istringstream stream(bytes);
    auto start = Clock::now();
    const auto w = parse(stream);
    auto parse_ns = ns(start);
    const auto n = w.commands.size();

    Samples batches;
    for (int i = 0; i < 7; ++i) batches.push_back(batch(w));
    auto ordered = batches;
    std::sort(ordered.begin(), ordered.end());
    auto median = ordered[ordered.size() / 2];
    if (median <= 0) throw std::runtime_error("clock resolution too low");

    Samples latency(n), overhead(n);
    for (auto& value : overhead) {
        auto before = Clock::now();
        value = ns(before);
    }
    {
        auto engine = make_indexed();
        for (std::size_t i = 0; i < n; ++i) {
            const auto& c = w.commands[i];
            auto before = Clock::now();
            engine->apply(c.seq, c.id, c.command);
            latency[i] = ns(before);
        }
    }

    // Keep the validation receipts for a separate encode-only pass.
    std::vector<Receipt> receipts;
    receipts.reserve(n);
    auto engine = make_indexed();
#ifdef COUNT_SCALAR_NEW
    auto before = allocations;
#endif
    for (const auto& c : w.commands) receipts.push_back(engine->apply(c.seq, c.id, c.command));
#ifdef COUNT_SCALAR_NEW
    auto calls = allocations - before;
#endif
    std::vector<std::string> lines(n);
    start = Clock::now();
    for (std::size_t i = 0; i < n; ++i) lines[i] = result(w.rows[i], receipts[i]).dump();
    auto encode_ns = ns(start);

    std::uint64_t hash = 14695981039346656037ULL;
    std::size_t trades = 0, rejects = 0;
    for (std::size_t i = 0; i < n; ++i) {
        for (unsigned char c : lines[i]) hash = (hash ^ c) * 1099511628211ULL;
        trades += receipts[i].new_trades().size();
        rejects += receipts[i].result.outcome != Outcome::accepted;
    }
    std::sort(latency.begin(), latency.end());
    std::sort(overhead.begin(), overhead.end());
    Json report{{"commands", n}, {"trades", trades}, {"rejects", rejects},
                {"receipt_fnv64", std::to_string(hash)}, {"parse_ns", parse_ns},
                {"encode_ns", encode_ns}, {"batch_ns", batches},
                {"commands_s", 1e9 * n / median}, {"trades_s", 1e9 * trades / median},
                {"p50_ns", latency[(n - 1) / 2]}, {"p99_ns", latency[n - 1 - n / 100]},
                {"clock_ns", overhead[(n - 1) / 2]},
                {"scalar_new", nullptr}, {"peak_rss_kib", nullptr}};
#ifdef COUNT_SCALAR_NEW
    report["scalar_new"] = calls;
#endif
#ifdef __linux__
    // ru_maxrss can inherit a larger pre-exec peak from the Python driver.
    // VmHWM covers only the address space of this benchmark process.
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.starts_with("VmHWM:")) {
            report["peak_rss_kib"] = std::stoull(line.substr(6));
            break;
        }
    }
#endif
    return report;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: marketreplay_bench FILE.jsonl\n";
        return 2;
    }
    try {
        std::ifstream input(argv[1], std::ios::binary);
        if (!input) throw std::runtime_error("cannot open input");
        std::ostringstream bytes;
        bytes << input.rdbuf();
        if (input.bad() || !bytes) throw std::runtime_error("empty or unreadable input");
        std::cout << measure(bytes.str()).dump() << '\n';
        return std::cout ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
