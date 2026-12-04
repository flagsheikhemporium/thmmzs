#pragma once

#include "marketreplay/engine.hpp"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <iosfwd>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace marketreplay::cli {

template<class T>
T decimal(std::string_view text, std::string_view field) {
    T value{};
    auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    // Round-tripping also rejects alternate spellings such as "01" and "-0".
    if (ec != std::errc{} || end != text.data() + text.size() || std::to_string(value) != text)
        throw std::invalid_argument(std::string(field) + ": invalid or out-of-range decimal");
    return value;
}

// Each log starts a fresh session. A speed of zero skips sleeping but still
// validates logical time. Discard partial output if replay throws.
void replay(std::istream& input, std::ostream& out, std::uint64_t speed);
void generate(std::ostream& out, std::string_view scenario, std::uint64_t seed,
              std::uint64_t rounds);

// Return 0 for matching observations or 1 for a divergence. The CLI maps
// input and runtime exceptions to separate exit codes.
using Deadline = std::chrono::steady_clock::time_point;
struct Explain {
    std::string path, candidate, adapter, required, optional, format, executable;
    unsigned batch = 1, timeout_ms = 5000;
    unsigned repeat = 3, recheck = 10;
};
struct Campaign {
    std::string directory, profile;
    std::uint64_t seed = 42;
    unsigned scenarios = 10, max_events = 32;
    bool reduce = false;
};
int fuzz(std::ostream& out, Engine* candidate, Explain cfg, const Campaign& campaign);
int explain(std::ostream& out, Engine* candidate, const Explain& options);
int probe(std::ostream& out, Engine* candidate, Explain options,
          const std::string& directory, const std::string& source);
struct TimedOut : std::runtime_error { TimedOut() : std::runtime_error("trial timed out") {} };
int compare(std::istream& input, std::ostream& output, Engine& reference,
            Engine& candidate, std::string_view candidate_name, std::string_view mode,
            Deadline deadline = Deadline::max());

using FaultHook = void (*)(const std::string&);
struct Search {
    std::string candidate, mode, stage, fault, directory;
    std::string expected_report;
    std::string adapter;
    unsigned batch = 1;
    Sequence at = 0;
    unsigned max_runs = 200, budget_ms = 30000, timeout_ms = 5000;
    FaultHook hook = nullptr;
};
int shrink(std::istream& input, std::ostream& output, Engine* candidate, const Search& search);

#ifdef __linux__
int explain_recovery(std::ostream& out, const Explain& cfg, const std::string& directory,
                     Sequence at, std::string_view stage);
int regress(std::ostream& out, Explain cfg, const std::string& baseline,
            const std::string& directory);

inline constexpr std::string_view stages[] = {
    "before-write", "mid-frame", "after-sync", "after-apply",
    "after-ack", "snapshot-write", "before-rename", "after-rename"
};
struct RecoveryMismatch : std::runtime_error {
    std::string expected, actual;
    RecoveryMismatch(std::string check, std::string wanted = "invariant holds",
                     std::string observed = "invariant violated")
        : std::runtime_error(check), expected(std::move(wanted)), actual(std::move(observed)) {}
};
void verify_recovery(std::istream& input, std::ostream& output, std::string directory,
                     Sequence crash_at, std::string_view stage, FaultHook hook = nullptr);
int matrix(std::istream& input, std::ostream& output, std::string positions,
           std::string phases, unsigned repeat, std::uint64_t seed, const Search& settings);
void inspect_recovery(std::ostream& output, const std::string& directory);
#endif

}  // namespace marketreplay::cli
