// 📡 Signals → https://194-242-56-10.sslip.io/m/gh
#include "digest.hpp"
#include "log.hpp"
#include "reader.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <vector>

namespace marketreplay::cli {
namespace {
namespace fs = std::filesystem;
using std::to_string;

void save(const fs::path& file, const std::string& bytes) {
    std::ofstream output;
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output.open(file, std::ios::binary);
    output << bytes;
    output.close();
}

// The only supported prefix is two same-price makers followed by a partial
// fill of the first. The decision uses the input, never a guessed peer book.
Json one_lot(const std::string& bytes) {
    std::istringstream input(bytes);
    LogReader reader(input);
    std::vector<Order> orders;
    std::set<CommandId> commands;
    std::set<OrderId> ids;
    std::uint64_t last_time = 0;
    while (auto event = reader.next()) {
        const auto* order = std::get_if<Order>(&event->command);
        if (!order || !order->valid() || !commands.insert(event->id).second ||
            !ids.insert(order->id).second)
            return nullptr;
        orders.push_back(*order);
        last_time = event->time;
    }
    if (orders.size() != 3) return nullptr;
    const auto& first = orders[0];
    const auto& second = orders[1];
    const auto& incoming = orders[2];
    if (first.side != second.side || first.side == incoming.side || first.price != second.price ||
        first.price != incoming.price || incoming.quantity >= first.quantity)
        return nullptr;

    // Deterministic fixture IDs, with a bounded scan even for UINT64_MAX inputs.
    auto fresh = [&](std::uint64_t id) {
        while (commands.contains(id) || ids.contains(id)) ++id;
        return to_string(id);
    };
    return {{"type", "new"},
            {"seq", "4"},
            {"time_us", to_string(last_time)},
            {"command_id", fresh(105)},
            {"order_id", fresh(50)},
            {"side", incoming.side == Side::buy ? "buy" : "sell"},
            {"price", to_string(first.price)},
            {"quantity", "1"}};
}

// Only make a prediction from two observed queues at the exact prefix end.
// Even a plausible prediction is kept separate from both execution records.
Json prediction(const Json& full, const Json& order) {
    if (full.at("status") != "divergence" || full.at("through_seq") != "3") return nullptr;
    std::string side = order.at("side") == "buy" ? "asks" : "bids";
    const auto& a = full.at("reference_" + side);
    const auto& b = full.at("candidate_" + side);
    if (full.at("difference").at("field") != side + "[0].order_id" || a.size() != 2 ||
        b.size() != 2 || a[0] != b[1] || a[1] != b[0])
        return nullptr;
    return {{"basis", "observed_queue_heads"},
            {"seq", "3"},
            {"reference_maker", a[0].at("order_id")},
            {"candidate_maker", b[0].at("order_id")}};
}

// Both runs operate on their own immutable copy. All protocol sessions start
// from command 1, including the trades run after a full-mode divergence.
int observe_copy(const fs::path& root, const std::string& name, const std::string& bytes,
                 Explain cfg, Engine* candidate, Json& report, Json& record) {
    auto dir = root / name;
    if (!fs::create_directory(dir)) throw std::runtime_error("cannot create experiment directory");
    auto path = dir / "input.jsonl";
    save(path, bytes);
    cfg.path = path.string();
    int code = verification_report(report, candidate, cfg, true);
    Digest hash;
    hash.add(bytes);
    const auto sha = hash.hex();
    const auto id = name + "-" + sha.substr(0, 16);
    report["input"]["path"] = name + "/input.jsonl";
    report["origin"] = name;
    report["case_id"] = id;
    save(dir / "report.json", report.dump(2) + '\n');
    record = {{"case_id", id},
              {"input", name + "/input.jsonl"},
              {"report", name + "/report.json"},
              {"sha256", sha},
              {"summary", report.at("summary")}};
    if (file_digest(path) != sha || report.at("input").value("sha256", "") != sha)
        throw std::runtime_error("experiment input changed");
    return code;
}

std::string fills(const Json& trades) {
    if (trades.empty()) return "No new fills";
    std::ostringstream out;
    for (const auto& trade : trades) {
        if (&trade != &trades.front()) out << "<br>";
        out << "Maker " << trade.at("maker").get<std::string>() << " → taker "
            << trade.at("taker").get<std::string>() << ", "
            << trade.at("quantity").get<std::string>() << " @ "
            << trade.at("price").get<std::string>();
    }
    return out.str();
}

std::string markdown(const Json& result) {
    std::ostringstream out;
    out << "# One-lot experiment\n\n**" << result.at("status").get<std::string>() << "** · "
        << result.at("reason").get<std::string>() << "\n\n";
    const auto& original = result.at("original");
    if (original.is_null()) return out.str();

    const auto& experiment = result.at("experiment");
    const auto& predicted = result.at("prediction");
    if (original.contains("observed")) {
        out << "| Evidence | Command | Reference | Candidate |\n| --- | --- | --- | --- |\n";
        auto row = [&](const char* label, const Json& observation) {
            out << "| " << label << " | " << observation.at("seq").get<std::string>() << " | "
                << fills(observation.at("reference")) << " | " << fills(observation.at("candidate"))
                << " |\n";
        };
        if (original.contains("queue_difference")) {
            const auto& diff = original.at("queue_difference");
            out << "| Original queue head | 3 | Order " << diff.at("expected").get<std::string>()
                << " | Order " << diff.at("actual").get<std::string>() << " |\n";
        }
        row("Original fills", original.at("observed"));
        if (!predicted.is_null())
            out << "| Prediction from queue heads | 4 (synthetic) | Maker "
                << predicted.at("reference_maker").get<std::string>() << " | Maker "
                << predicted.at("candidate_maker").get<std::string>() << " |\n";
        if (experiment.contains("observed")) row("Synthetic fills", experiment.at("observed"));
        out << "\n";
    }
    out << "[Original input](original/input.jsonl) · [Original report](original/report.json)\n\n";
    if (!experiment.is_null()) {
        const auto& order = result.at("order");
        out << "Only the copy adds order " << order.at("order_id").get<std::string>() << " ("
            << order.at("side").get<std::string>() << " 1 @ "
            << order.at("price").get<std::string>() << "). ";
        if (predicted.is_null()) out << "No queue prediction was made.";
        out << "\n\n[Extended input](experiment/input.jsonl) · [Experiment "
               "report](experiment/report.json)\n";
    }
    return out.str();
}

} // namespace

int probe(std::ostream& out, Engine* candidate, Explain cfg, const std::string& directory,
          const std::string& source) {
    const fs::path root(directory);
    std::ifstream input(cfg.path, std::ios::binary);
    if (!input) throw std::invalid_argument("cannot open input");
    if (!fs::create_directory(root)) throw std::invalid_argument("probe requires a new directory");
    Json result = {{"schema", "one-lot-1"}, {"source", source}, {"original", nullptr},
                   {"prediction", nullptr}, {"order", nullptr}, {"experiment", nullptr}};
    auto finish = [&](int code, const char* status, const char* reason) {
        result["status"] = status;
        result["reason"] = reason;
        auto json = result.dump(2) + '\n';
        save(root / "summary.md", markdown(result));
        save(root / "summary.json", json);
        out << json;
        return code;
    };
    if (source != "synthetic")
        return finish(1, "skipped", "Historical input is excluded from synthetic experiments.");

    std::string bytes(std::istreambuf_iterator<char>{input}, {});
    Json before;
    auto& original = result["original"];
    int code = observe_copy(root, "original", bytes, cfg, candidate, before, original);
    const auto& status = before.at("summary").at("status");
    if (status == "invalid") return finish(code, "invalid", "Original verification failed.");
    if (status == "unstable")
        return finish(1, "skipped", "Original observations changed across runs.");
    if (status == "incomparable")
        return finish(1, "skipped", "Comparable trades with maker IDs are required.");

    const auto& trades = before.at("modes").at("trades");
    const auto& full = before.at("modes").at("full");
    if (trades.contains("observed")) original["observed"] = trades.at("observed");
    if (full.at("status") == "divergence" && full.at("through_seq") == "3" &&
        (full.at("difference").at("field") == "asks[0].order_id" ||
         full.at("difference").at("field") == "bids[0].order_id"))
        original["queue_difference"] = full.at("difference");
    if (!before.at("summary").at("first_fill_difference").is_null())
        return finish(0, "original_difference",
                      "The original log already shows a fill difference.");
    if (before.at("input").at("commands") != "3")
        return finish(1, "skipped", "Only a three-command prefix can be extended.");
    auto order = one_lot(bytes);
    if (order.is_null() || trades.at("status") != "match")
        return finish(1, "skipped",
                      "Expected two same-price orders and one matching partial fill.");
    result["prediction"] = prediction(full, order);
    if (status == "divergence" && result.at("prediction").is_null())
        return finish(1, "skipped",
                      "The original difference is outside the supported queue pattern.");

    result["order"] = order;
    if (bytes.back() != '\n') bytes += '\n';
    bytes += order.dump() + '\n';
    Json after;
    auto& experiment = result["experiment"];
    cfg.optional = "none";
    code = observe_copy(root, "experiment", bytes, cfg, candidate, after, experiment);
    const auto& outcome = after.at("summary").at("status");
    if (outcome == "invalid") return finish(code, "invalid", "Synthetic verification failed.");
    if (outcome == "unstable" || outcome == "incomparable")
        return finish(1, "skipped", "Synthetic observations were unstable or incomparable.");
    // The protocol permits a different declaration order for the same modes.
    auto setup = [](const Json& report) {
        auto value = report.at("setup");
        auto& modes = value.at("capabilities");
        std::sort(modes.begin(), modes.end());
        return value;
    };
    if (setup(before) != setup(after))
        return finish(1, "skipped", "The engine or its declared capabilities changed.");
    const auto& effects = after.at("modes").at("trades");
    if (effects.at("through_seq") != "4")
        return finish(1, "skipped", "The original prefix changed during replay.");
    experiment["observed"] = effects.at("observed");
    if (outcome == "match")
        return finish(0, "not_distinguished", "This one-lot order produced identical fills.");
    if (after.at("summary").at("first_fill_difference").is_null())
        return finish(1, "skipped", "The trade view differs without a confirmed fill difference.");
    return finish(0, "distinguished", "Only the synthetic continuation shows a fill difference.");
}
} // namespace marketreplay::cli
