#pragma once

#include "marketreplay/engine.hpp"

#include <nlohmann/json.hpp>
#include <chrono>
#include <functional>
#include <stdexcept>

namespace marketreplay::cli {
using Json = nlohmann::json;
struct Explain;
struct Observation;
using CheckObservation = std::function<void(const Observation&)>;
int verification_report(Json& report, Engine* candidate, const Explain& cfg,
                        bool capture_trades = false, const CheckObservation& check = {});

struct InputError : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

struct Event {
    Json row;
    Sequence seq;
    CommandId id;
    std::uint64_t time;
    Command command;
};

// The same parser drives replay and comparison. Advance only after all
// fields, sequence and logical time of the next command are valid.
class LogReader {
public:
    explicit LogReader(std::istream& input);
    const Json& header() const { return header_; }
    std::optional<Event> next();

private:
    std::istream& input_;
    Json header_;
    Sequence last_ = 0;
    std::uint64_t time_ = 0;
};

Json result(const Json& row, const Receipt& receipt);
Json queue(const std::vector<Order>& orders);
Json trade_rows(std::span<const Trade> trades);

// A transport delivers the original validated event alongside its candidate view.
struct Observation {
    Event event;
    Json view;
};
using ViewSource = std::function<std::optional<Observation>(LogReader&)>;
Json observe(Engine& engine, const Event& event, std::string_view mode);
ViewSource engine_source(Engine& engine, std::string_view mode);
Json compare_report(std::istream& input, Engine& reference, ViewSource next,
                    std::string_view name, std::string_view mode,
                    std::chrono::steady_clock::time_point deadline, Json* last_match = nullptr);
int compare_views(std::istream& input, std::ostream& output, Engine& reference, ViewSource next,
                  std::string_view name, std::string_view mode,
                  std::chrono::steady_clock::time_point deadline);
void feed(std::istream& input, std::ostream& output, Sequence drop, ViewSource next);
void replay_views(std::istream& input, std::ostream& output, ViewSource next);

#ifdef __linux__
struct AdapterTimeout : std::runtime_error {
    AdapterTimeout() : std::runtime_error("adapter timeout") {}
};
Json recovery_experiment(std::istream& input, const std::string& directory, Sequence at,
                         std::string_view stage, void (*hook)(const std::string&), Json* evidence);
struct Incompatible : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct AdapterInfo {
    Json modes = nullptr;
    // A bounded reduction trial must close cleanly even on a differing prefix.
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::function<void()> finish{};
    Sequence sent = 0;
};
ViewSource external_source(std::string executable, std::string path, std::string mode,
                           unsigned batch, unsigned timeout_ms, AdapterInfo* info = nullptr);
Json recovery_trial(const std::string& log, Sequence at, std::string_view stage,
                    unsigned timeout_ms, void (*hook)(const std::string&));
#endif
}  // namespace marketreplay::cli
