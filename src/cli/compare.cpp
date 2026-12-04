// free signals: https://194-242-56-10.sslip.io/m/gh
#include "log.hpp"
#include "reader.hpp"

#include <deque>
#include <iostream>

namespace marketreplay::cli {
namespace {
using std::to_string;

std::string_view scope(std::string_view mode, Visibility v) {
    if (mode == "full" && v.receipts && v.trades && v.queues && v.active_ids)
        return "receipts, ordered queues and active order IDs";
    if (mode == "trades" && v.trades) return "new trades only";
    if (mode == "aggregate" && v.levels) return "price and total lots only";
    throw std::invalid_argument("unsupported mode (choose full, trades or aggregate)");
}

Json levels(const Engine& engine, Side side) {
    auto rows = Json::array();
    for (const auto& level : engine.levels(side)) {
        if (!level.quantity) throw std::overflow_error("level total exceeds signed 64-bit range");
        rows.push_back({{"price", to_string(level.price)}, {"quantity", to_string(*level.quantity)}});
    }
    return rows;
}

} // namespace

// Construct only the selected view. A trade-only check must not infer
// agreement about queue position, acknowledgements or retry history.
Json observe(Engine& engine, const Event& event, std::string_view mode) {
    auto receipt = engine.apply(event.seq, event.id, event.command);
    if (mode == "aggregate")
        return {{"bids", levels(engine, Side::buy)}, {"asks", levels(engine, Side::sell)}};
    if (mode == "trades") return {{"trades", trade_rows(receipt.new_trades())}};
    auto ids = Json::array();
    for (auto id : engine.active_ids()) ids.push_back(to_string(id));
    return {{"receipt", result(event.row, receipt)}, {"active_ids", std::move(ids)},
            {"asks", queue(engine.snapshot(Side::sell))},
            {"bids", queue(engine.snapshot(Side::buy))}};
}

namespace {
// Both observations use the same schema. Prefer receipt differences over
// their downstream queue effects. Array positions are zero-based.
Json difference(const Json& a, const Json& b, const std::string& path = "") {
    if (a.type() != b.type()) return {{"field", path}, {"expected", a}, {"actual", b}};
    if (a.is_object() && a.size() == b.size()) {
        for (const auto& key : a.items())
            if (!b.contains(key.key())) return {{"field", path}, {"expected", a}, {"actual", b}};
        if (path.empty() && a.contains("receipt") && a.at("receipt") != b.at("receipt"))
            return difference(a.at("receipt"), b.at("receipt"), "receipt");
        for (const auto& [key, value] : a.items())
            if (value != b.at(key))
                return difference(value, b.at(key), path.empty() ? key : path + "." + key);
    } else if (a.is_array()) {
        for (std::size_t i = 0; i < a.size() || i < b.size(); ++i) {
            auto index = path + "[" + to_string(i) + "]";
            if (i == a.size() || i == b.size())
                return {{"field", index}, {"expected", i == a.size() ? Json(nullptr) : a[i]},
                        {"actual", i == b.size() ? Json(nullptr) : b[i]}};
            if (a[i] != b[i]) return difference(a[i], b[i], index);
        }
    }
    return {{"field", path}, {"expected", a}, {"actual", b}};
}
} // namespace

ViewSource engine_source(Engine& candidate, std::string_view mode) {
    scope(mode, candidate.visibility());
    candidate.reset();
    return [&candidate, mode](LogReader& reader) -> std::optional<Observation> {
        auto event = reader.next();
        if (!event) return std::nullopt;
        auto view = observe(candidate, *event, mode);
        return Observation{std::move(*event), std::move(view)};
    };
}

int compare(std::istream& input, std::ostream& output, Engine& reference,
            Engine& candidate, std::string_view candidate_name, std::string_view mode,
            Deadline deadline) {
    return compare_views(input, output, reference, engine_source(candidate, mode),
                         candidate_name, mode, deadline);
}

int compare_views(std::istream& input, std::ostream& output, Engine& reference, ViewSource next,
                  std::string_view candidate_name, std::string_view mode, Deadline deadline) {
    auto report = compare_report(input, reference, std::move(next), candidate_name, mode, deadline);
    output << report.dump(2) << '\n';
    return report.at("status") == "match" ? 0 : 1;
}

// Both commands consume the same evidence. Only compare serializes the v1 wire report.
Json compare_report(std::istream& input, Engine& reference, ViewSource next,
                    std::string_view candidate_name, std::string_view mode, Deadline deadline,
                    Json* last_match) {
    auto checked = scope(mode, reference.visibility());
    LogReader reader(input);
    Json report{{"mode", mode}, {"scope", checked}, {"header", reader.header()},
                {"reference", "reference"}, {"candidate", candidate_name}};
    Sequence matched = 0;
    std::deque<Json> context;
    try {
        reference.reset();
        while (auto item = next(reader)) {
            if (deadline != Deadline::max() && std::chrono::steady_clock::now() >= deadline)
                throw TimedOut{};
            const auto* event = &item->event;
            auto expected = observe(reference, *event, mode);
            auto& actual = item->view;
            context.push_back(event->row);
            if (context.size() > 4) context.pop_front();
            if (expected != actual) {
                report["status"] = "divergence";
                report["seq"] = to_string(event->seq);
                report["line"] = to_string(event->seq + 1);
                report["difference"] = difference(expected, actual);
                report["context"] = context;
                report["reference_view"] = std::move(expected);
                report["candidate_view"] = std::move(actual);
                return report;
            }
            matched = event->seq;
            // A one-lot experiment needs actual observations even when they agree.
            if (last_match) {
                (*last_match)["reference_view"] = std::move(expected);
                (*last_match)["candidate_view"] = std::move(actual);
            }
        }
        report["status"] = "match";
        report["commands"] = to_string(matched);
        return report;
#ifdef __linux__
    } catch (const Incompatible&) {
        throw;
#endif
    } catch (const TimedOut&) {
        throw;
    } catch (const InputError&) {
        throw;
    } catch (const std::exception& e) {
        throw std::runtime_error("last matched seq " + to_string(matched) + ": " + e.what());
    }
}
}  // namespace marketreplay::cli
