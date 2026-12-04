#include "log.hpp"
#include "reader.hpp"
#include "digest.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace marketreplay::cli {
namespace {
namespace fs = std::filesystem;

void save(const fs::path& path, const std::string& text) {
    std::ofstream stream;
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream.open(path, std::ios::binary);
    stream << text;
    stream.close();
}

// Protocol 1 promises no durability. Observe once, without a reconnect or
// automatic retry. Even a valid applied reply cannot establish a WAL position.
int observe_peer(const Explain& cfg, const std::string& bytes, Sequence count, Json& report) {
    report["kind"] = "external";
    report["mode"] = cfg.required;
    report["adapter_sha256"] = file_digest(cfg.adapter);
    report["timeout_ms"] = cfg.timeout_ms;
    report["durability"] = "unknown";
    report["recovery_verified"] = false;
    report["outstanding"] = nullptr;
    report["retried"] = false;
    std::istringstream input(bytes);
    LogReader reader(input);
    AdapterInfo info;
    Sequence replies = 0;
    auto next = external_source(cfg.adapter, cfg.path, cfg.required, 1, cfg.timeout_ms, &info);
    auto finish = [&](int code, const char* status, const char* error) {
        report["status"] = status;
        report["sent"] = info.sent;
        report["applied_replies"] = replies;
        if (error) {
            report["error"] = error;
            report["phase"] = (code == 1 || info.modes.is_null()) ? "handshake"
                              : replies == count                  ? "shutdown"
                                                                  : "batch";
        }
        if (info.sent > replies) {
            // Batch size one means only this last command is in doubt.
            std::istringstream copy(bytes);
            LogReader events(copy);
            while (auto event = events.next()) {
                if (event->seq == info.sent) {
                    report["outstanding"] = {{"command", event->row},
                                             {"ack_received", false},
                                             {"applied", "unknown"},
                                             {"business_effect", "unknown"}};
                    break;
                }
            }
        }
        return code;
    };
    try {
        while (auto item = next(reader)) replies = item->event.seq;
        return finish(0, "observed", nullptr);
    } catch (const AdapterTimeout& e) {
        return finish(3, "timeout", e.what());
    } catch (const Incompatible& e) {
        return finish(1, "incomparable", e.what());
    } catch (const std::exception& e) {
        return finish(3, "invalid", e.what());
    }
}

std::string markdown(const Json& report) {
    std::ostringstream out;
    out << "# Recovery evidence\n\n[Saved input](input.jsonl) · [JSON report](report.json)\n\n";
    if (report.at("kind") == "external") {
        out << "**External peer · " << report.at("status").get<std::string>() << "**\n\n"
            << "Complete command frames sent: " << report.at("sent")
            << ". Valid applied replies: " << report.at("applied_replies") << ".\n\n";
        if (!report.at("outstanding").is_null()) {
            const auto& cmd = report.at("outstanding").at("command");
            out << "No valid acknowledgement for sequence " << cmd.at("seq").get<std::string>()
                << " (command " << cmd.at("command_id").get<std::string>()
                << "). Application and business effects are **unknown**.\n\n";
        }
        out << "Durability is **unknown**. Protocol 1 supplies no persistence evidence. "
               "No retry or recovery was attempted.\n";
        return out.str();
    }

    const auto& run = report.at("verification");
    const auto& before = report.at("before_crash");
    const auto& command = report.at("command");
    auto yes = [](const Json& flag) { return flag.get<bool>() ? "yes" : "no"; };
    out << "Sequence **" << run.at("crash_at") << "** · command "
        << command.at("command_id").get<std::string>() << " · order "
        << command.at("order_id").get<std::string>() << " · " << run.at("stage").get<std::string>()
        << "\n\n"
        << "| Boundary | Observed |\n| --- | --- |\n"
        << "| Submitted to writer | " << yes(before.at("submitted")) << " |\n"
        << "| WAL sync completed | " << yes(before.at("wal_synced")) << " |\n"
        << "| Applied before crash | " << yes(before.at("applied")) << " |\n"
        << "| ACK received by parent | " << yes(before.at("ack_received")) << " |\n"
        << "| Present after recovery, before retry | " << yes(report.at("recovered_before_retry"))
        << " |\n\nAcknowledged through " << run.at("acknowledged") << ". Recovered through "
        << run.at("recovered").at("watermark") << ".\n\n";
    const auto& retry = report.at("retry");
    if (retry.is_null()) {
        out << "The parent received the ACK. No transport retry was needed.\n";
    } else {
        const auto& receipt = retry.at("receipt");
        out << "## Transport retry\n\n"
            << (retry.at("position_already_recovered").get<bool>()
                    ? "The recovered log already contained this position."
                    : "The retry supplied a missing log position.")
            << " Original result sequence " << receipt.at("original_seq").get<std::string>()
            << ". Cached result: " << yes(receipt.at("replayed")) << ".\n\n"
            << "| Evidence | Fills | Cancelled lots |\n| --- | ---: | ---: |\n"
            << "| Returned receipt | " << receipt.at("trades").size() << " | "
            << receipt.at("cancelled").get<std::string>() << " |\n"
            << "| New effects on retry | " << retry.at("new_trades").size() << " | "
            << retry.at("newly_cancelled").get<std::string>() << " |\n";
        for (const auto& t : receipt.at("trades"))
            out << "\nReceipt fill: maker " << t.at("maker").get<std::string>() << " → taker "
                << t.at("taker").get<std::string>() << ", " << t.at("quantity").get<std::string>()
                << " lots at " << t.at("price").get<std::string>() << " ticks.\n";
    }
    out << "\nFinal sequence " << run.at("final_watermark")
        << ". Duplicate trades: " << run.at("duplicate_trades") << ".\n";
    return out.str();
}
} // namespace

int explain_recovery(std::ostream& out, const Explain& cfg, const std::string& directory,
                     Sequence at, std::string_view stage) {
    // Validate the entire immutable log before sending anything to a peer.
    std::ifstream file(cfg.path, std::ios::binary);
    if (!file) throw std::invalid_argument("cannot open input");
    std::string bytes(std::istreambuf_iterator<char>{file}, {});
    std::istringstream input(bytes);
    LogReader reader(input);
    Sequence count = 0;
    while (reader.next()) ++count;
    if (at > count) throw std::invalid_argument("crash-at outside input");
    const fs::path root(directory);
    if (!fs::create_directory(root)) throw std::invalid_argument("--dir must name a new directory");
    save(root / "input.jsonl", bytes);
    Digest digest;
    digest.add(bytes);
    Json report = {{"schema", "recovery-evidence-1"},
                   {"header", reader.header()},
                   {"commands", count},
                   {"input_sha256", digest.hex()}};
    int code = 0;
    if (cfg.adapter.empty()) {
        report["kind"] = "single_writer";
        std::istringstream replay(bytes);
        report["verification"] =
            recovery_experiment(replay, (root / "state").string(), at, stage, nullptr, &report);
        report["status"] = "match";
    } else {
        code = observe_peer(cfg, bytes, count, report);
    }
    auto text = report.dump(2) + '\n';
    save(root / "summary.md", markdown(report));
    save(root / "report.json", text);
    out << text;
    return code;
}
} // namespace marketreplay::cli
