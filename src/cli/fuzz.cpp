#include "digest.hpp"
#include "log.hpp"
#include "reader.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <sstream>

namespace marketreplay::cli {
namespace {
namespace fs = std::filesystem;
using std::to_string;

void save(const fs::path& file, const std::string& bytes) {
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(file, std::ios::binary);
    out << bytes;
    out.close();
}

// A separate seed for each fresh session makes a single failure replayable.
// Consume one draw at a time, without implementation-specific distributions.
std::string generate_case(const Campaign& cfg, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    const auto count = 6 + rng() % (cfg.max_events - 5);
    Json header = {
        {"type", "header"},        {"format", "1"},          {"rules", Session::rules_version},
        {"instrument", "TEST"},    {"session", "synthetic"}, {"price_unit", "tick"},
        {"quantity_unit", "lot"},  {"generator", "1"},       {"scenario", "fuzz-v1-" + cfg.profile},
        {"seed", to_string(seed)}, {"rounds", "1"}};
    std::string bytes = header.dump() + '\n';
    std::vector<Json> rows;
    std::uint64_t time = 0;
    auto send = [&](Json row) {
        if (rows.size() >= 4) time += rng() % 2;
        row["time_us"] = to_string(time);
        row["seq"] = to_string(rows.size() + 1);
        rows.push_back(row);
        bytes += row.dump() + '\n';
    };
    auto post = [&](bool buy, Price p, Quantity q) {
        // Use descending IDs so that ID sorting cannot mimic arrival priority.
        auto id = to_string(10000 - rows.size());
        send({{"type", "new"},
              {"command_id", to_string(rows.size() + 1)},
              {"order_id", id},
              {"side", buy ? "buy" : "sell"},
              {"price", to_string(p)},
              {"quantity", to_string(q)}});
        return id;
    };
    auto cancel = [&](const std::string& id) {
        send({{"type", "cancel"}, {"order_id", id}, {"command_id", to_string(rows.size() + 1)}});
    };
    const bool buy = rng() % 2;
    const Price price = 98 + rng() % 5;
    const Quantity lots = 3 + rng() % 24;
    const Quantity partial = 1 + rng() % (lots - 1);
    const auto first = post(buy, price, lots);
    const bool sweep = seed % 3 == 2;
    const Price better = price + (buy ? 1 : -1);
    post(buy, sweep ? better : price, 2 + rng() % 20);
    if (sweep) {
        post(!buy, price, lots + 25);
        post(buy, price, 1);
    } else {
        post(!buy, price, partial);
        if (seed % 3 == 0)
            post(!buy, price, 1);
        else
            cancel(first);
    }
    if (cfg.profile == "retry") send(rows.back());

    // Reserve a price outside the random crossing range for live-only cancels.
    // This keeps the limit profile usable with trades-only peers like Liquibook.
    std::vector<std::string> live;
    while (rows.size() < count) {
        auto choice = rng() % 10;
        if (choice == 0 && cfg.profile == "retry") {
            send(rows[rng() % rows.size()]);
        } else if (choice < 3 && !live.empty()) {
            auto index = rng() % live.size();
            cancel(live[index]);
            live.erase(live.begin() + index);
        } else if (choice < 4) {
            live.push_back(post(false, 120, 1 + rng() % 24));
        } else {
            const bool side = rng() % 2;
            const Price p = 97 + rng() % 7;
            post(side, p, 1 + rng() % 24);
        }
    }
    return bytes;
}

// A flat ledger driven by the observed fills. It never calls either engine.
// Equal prices retain insertion order, including when timestamps are identical.
class Properties {
    bool full;
    std::vector<Order> open;
    std::map<CommandId, Json> seen;

    bool check_book(const Json& view) const {
        auto sorted = open;
        std::stable_sort(sorted.begin(), sorted.end(), [](auto a, auto b) {
            if (a.side != b.side) return a.side == Side::buy;
            return a.side == Side::buy ? a.price > b.price : a.price < b.price;
        });
        std::size_t asks = 0, bids = 0;
        for (const auto& order : sorted) {
            bool buy = order.side == Side::buy;
            const auto& side = view.at(buy ? "bids" : "asks");
            auto index = buy ? bids++ : asks++;
            if (index >= side.size()) return false;
            const auto& row = side.at(index);
            if (row.at("order_id") != to_string(order.id) ||
                row.at("price") != to_string(order.price) ||
                row.at("quantity") != to_string(order.quantity))
                return false;
        }
        return asks == view.at("asks").size() && bids == view.at("bids").size();
    }

    const char* inspect(const Observation& item) {
        const auto& e = item.event;
        const auto& view = item.view;
        const auto& receipt = full ? view.at("receipt") : view;
        const auto& trades = receipt.at("trades");
        auto [original, fresh] = seen.emplace(e.id, receipt);
        if (!fresh) {
            if (!full) return trades.empty() ? nullptr : "duplicate_effect";
            auto expected = original->second;
            expected["seq"] = e.row.at("seq");
            expected["time_us"] = e.row.at("time_us");
            expected["replayed"] = true;
            expected["new_trade_count"] = "0";
            expected["newly_cancelled"] = "0";
            return receipt == expected ? nullptr : "retry_receipt";
        }
        if (full && (receipt.at("replayed") != false ||
                     receipt.at("new_trade_count") != to_string(trades.size())))
            return "fresh_effect";
        if (auto cancel = std::get_if<Cancel>(&e.command)) {
            auto it =
                std::find_if(open.begin(), open.end(), [&](auto o) { return o.id == cancel->id; });
            if (!trades.empty() || it == open.end()) return "cancel";
            if (full && (receipt.at("newly_cancelled") != to_string(it->quantity) ||
                         receipt.at("cancelled") != to_string(it->quantity)))
                return "cancel_quantity";
            open.erase(it);
            return nullptr;
        }

        auto incoming = std::get<Order>(e.command);
        const bool buy = incoming.side == Side::buy;
        auto crosses = [&](const auto& maker) {
            return maker.side != incoming.side &&
                   (buy ? maker.price <= incoming.price : maker.price >= incoming.price);
        };
        for (const auto& trade : trades) {
            auto best = open.end();
            for (auto it = open.begin(); it != open.end(); ++it) {
                if (!crosses(*it)) continue;
                if (best == open.end() || (buy ? it->price < best->price : it->price > best->price))
                    best = it;
            }
            if (best == open.end() || trade.at("taker") != to_string(incoming.id))
                return "unexpected_fill";
            if (trade.at("maker") != to_string(best->id)) return "price_time_priority";
            if (trade.at("price") != to_string(best->price)) return "limit_or_maker_price";
            const auto lots = std::min(best->quantity, incoming.quantity);
            if (lots <= 0 || trade.at("quantity") != to_string(lots)) return "fill_quantity";
            incoming.quantity -= lots;
            best->quantity -= lots;
            if (!best->quantity) open.erase(best);
        }
        if (incoming.quantity && std::any_of(open.begin(), open.end(), crosses))
            return "missing_fill";
        if (full && (receipt.at("remaining") != to_string(incoming.quantity) ||
                     receipt.at("newly_cancelled") != "0"))
            return "quantity_conservation";
        if (incoming.quantity) open.push_back(incoming);
        return nullptr;
    }

  public:
    explicit Properties(bool full_mode) : full(full_mode) {}
    Json violation = nullptr;
    Sequence checked = 0;
    void observe(const Observation& item) {
        if (!violation.is_null()) return;
        checked = item.event.seq;
        auto problem = inspect(item);
        if (!problem && full && !check_book(item.view)) problem = "queue_order_or_quantity";
        if (problem)
            violation = {{"seq", to_string(checked)},
                         {"property", problem},
                         {"event", item.event.row},
                         {"view", item.view}};
    }
};
} // namespace

int fuzz(std::ostream& out, Engine* candidate, Explain cfg, const Campaign& campaign) {
    if (cfg.required != "full" && cfg.required != "trades")
        throw std::invalid_argument("fuzz requires full or trades");
    if (campaign.profile != "limit" && campaign.profile != "retry")
        throw std::invalid_argument("expected --profile limit|retry");
    if (!campaign.scenarios || campaign.scenarios > 100000 || campaign.max_events < 6 ||
        campaign.max_events > 512 || !cfg.timeout_ms || cfg.timeout_ms > 60000)
        throw std::invalid_argument(
            "expected scenarios 1..100000, max-events 6..512, timeout-ms 1..60000");
    const fs::path root(campaign.directory);
    if (root.empty() || !fs::create_directory(root))
        throw std::invalid_argument("fuzz requires a new --dir");
    const bool full = cfg.required == "full";
    Json summary = {{"schema", "fuzz-1"},
                    {"seed", to_string(campaign.seed)},
                    {"generator", "fuzz-v1"},
                    {"profile", campaign.profile},
                    {"mode", cfg.required},
                    {"max_events", campaign.max_events},
                    {"requested", campaign.scenarios},
                    {"candidate", cfg.candidate},
                    {"cases", Json::array()},
                    {"reduction", nullptr},
                    {"unobserved", full ? Json::array()
                                        : Json::array({"resting_queue", "open_quantity",
                                                       "cancel_receipt", "retry_receipt"})}};
    std::uint64_t total = 0;
    auto finish = [&](int code, const std::string& status) {
        summary["status"] = status;
        summary["scenarios"] = summary.at("cases").size();
        summary["events_checked"] = total;
        auto text = summary.dump(2) + '\n';
        save(root / "summary.json", text);
        out << text;
        return code;
    };
    for (unsigned i = 0; i < campaign.scenarios; ++i) {
        auto seed = campaign.seed + i;
        auto bytes = generate_case(campaign, seed);
        auto name = "case-" + to_string(i + 1) + ".jsonl";
        cfg.path = (root / name).string();
        save(cfg.path, bytes);
        Digest hash;
        hash.add(bytes);
        const auto sha = hash.hex();
        Properties properties(full);
        Json report;
        auto code = verification_report(report, candidate, cfg, true,
                                        [&](const Observation& row) { properties.observe(row); });
        report["input"]["path"] = name;
        auto status = report.at("summary").at("status").get<std::string>();
        if (status == "match" && !properties.violation.is_null()) status = "property_failure";
        auto& cases = summary["cases"];
        cases.push_back({{"seed", to_string(seed)},
                         {"input", name},
                         {"sha256", sha},
                         {"status", status},
                         {"checked", properties.checked},
                         {"violation", properties.violation}});
        total += properties.checked;
        const auto& setup = report.at("setup");
        if (!i) summary["setup"] = setup;
        if (status != "invalid" &&
            (setup != summary.at("setup") || report.at("input").at("sha256") != sha ||
             file_digest(cfg.path) != sha ||
             (!candidate && setup.at("adapter_sha256") != file_digest(cfg.adapter)))) {
            cases.back()["status"] = status = "invalid";
            summary["error"] = "Input or adapter setup changed during campaign";
            code = 3;
        }
        if (status == "match") continue;
        save(root / "failure.json", report.dump(2) + '\n');
        summary["failure"] = "failure.json";
        // Only reduce the exact stable differential witness. A property failure
        // with matching peers has no comparison signature for the reducer.
        if (campaign.reduce && status == "divergence") {
            Search search;
            search.candidate = cfg.candidate;
            search.adapter = cfg.adapter;
            search.mode = cfg.required;
            search.timeout_ms = cfg.timeout_ms;
            search.directory = (root / "reduced").string();
            search.expected_report = report.at("evidence").at("runs").front().at("report").dump();
            std::istringstream input(bytes);
            std::ostringstream result;
            try {
                int rc = shrink(input, result, candidate, search);
                summary["reduction"] = Json::parse(result.str());
                if (rc) return finish(1, summary.at("reduction").at("status").get<std::string>());
            } catch (const std::exception& e) {
                summary["error"] = e.what();
                return finish(3, "invalid");
            }
        }
        return finish(code ? code : 1, status);
    }
    return finish(0, "match");
}
} // namespace marketreplay::cli
