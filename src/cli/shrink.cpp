// free signals: https://194-242-56-10.sslip.io/m/gh
#include "digest.hpp"
#include "log.hpp"
#include "reader.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <sstream>
#include <unordered_map>

namespace marketreplay::cli {
namespace {
using Clock = std::chrono::steady_clock;
using Millis = std::chrono::milliseconds;
using Selection = std::vector<std::size_t>;
using std::to_string;

// Keep original row indexes throughout the search. Only the serialized
// trial gets fresh, consecutive positions. Time, command and order IDs stay put.
struct Source {
    Json header;
    std::vector<Event> rows;
    std::vector<Selection> depends;

    explicit Source(std::istream& input) {
        LogReader reader(input);
        header = reader.header();
        std::unordered_map<CommandId, std::size_t> first;
        std::unordered_map<OrderId, std::size_t> accepted;
        while (auto event = reader.next()) {
            auto i = rows.size();
            auto [request, fresh] = first.emplace(event->id, i);
            auto& dependencies = depends.emplace_back();
            // A retry or conflicting reuse must not turn into a first delivery.
            if (!fresh) dependencies.push_back(request->second);
            auto id = std::visit([](const auto& cmd) { return cmd.id; }, event->command);
            auto prior = accepted.find(id);
            if (prior != accepted.end()) dependencies.push_back(prior->second);
            else if (auto order = std::get_if<Order>(&event->command); fresh && order && order->valid())
                accepted.emplace(id, i);
            rows.push_back(std::move(*event));
        }
    }

    std::string render(const Selection& keep) const {
        std::string text = header.dump() + '\n';
        for (std::size_t i = 0; i < keep.size(); ++i) {
            auto row = rows[keep[i]].row;
            row["seq"] = to_string(i + 1);
            text += row.dump() + '\n';
        }
        return text;
    }

    // During chunk reduction remove orphaned descendants with their parent.
    // In the final single-deletion pass skip illegal deletions instead.
    Selection remove(const Selection& keep, std::size_t begin, std::size_t end, bool cascade) const {
        std::vector<bool> present(rows.size());
        Selection trial;
        for (std::size_t i = 0; i < keep.size(); ++i) {
            if (i >= begin && i < end) continue;
            auto index = keep[i];
            const auto& refs = depends[index];
            if (std::any_of(refs.begin(), refs.end(), [&](auto ref) { return !present[ref]; })) {
                if (!cascade) return {};
                continue;
            }
            present[index] = true;
            trial.push_back(index);
        }
        return trial;
    }

    // Preserve the triggering order's counterparties even when the first
    // differing field is just a price, or a recovery check fails after a fill.
    Json relationship(const Selection& keep, std::size_t pos) const {
        Session session;
        for (std::size_t i = 0; i <= pos; ++i) {
            const auto& r = rows[keep[i]];
            auto receipt = session.process(i + 1, r.id, r.command);
            if (i == pos) {
                return {{"command_id", r.row.at("command_id")}, {"order_id", r.row.at("order_id")},
                        {"operation", r.row.at("type")}, {"outcome", result(r.row, receipt).at("outcome")},
                        {"replayed", receipt.replayed}, {"trades", trade_rows(receipt.result.trades)}};
            }
        }
        throw std::logic_error("missing trigger");
    }
};

struct TrialResult {
    Json report;
    Json signature;
    std::size_t position = 0;
};

std::size_t locate(const Selection& keep, std::size_t anchor) {
    auto found = std::lower_bound(keep.begin(), keep.end(), anchor);
    return found == keep.end() || *found != anchor ? keep.size() : found - keep.begin();
}

struct Replay {
    const Source& source;
    const Search& settings;
    Engine* candidate;
    Json capabilities = nullptr;

    Json comparison(const std::string& text, unsigned timeout) {
        std::istringstream input(text);
        auto deadline = Clock::now() + Millis(timeout);
        auto reference = make_reference();
#ifdef __linux__
        if (!settings.adapter.empty()) {
            // Never reconnect to the original path. Each trial is a different
            // stream and owns one new peer, including its handshake and exit.
            AdapterInfo info{capabilities, deadline};
            auto next = external_source(settings.adapter, "", settings.mode, settings.batch,
                                        timeout, &info);
            auto report = compare_report(input, *reference, std::move(next), "external",
                                         settings.mode, deadline);
            if (report.at("status") == "divergence") info.finish();
            if (Clock::now() >= deadline) throw TimedOut{};
            if (capabilities.is_null()) capabilities = info.modes;
            return report;
        }
#endif
        return compare_report(input, *reference, engine_source(*candidate, settings.mode),
                              settings.candidate, settings.mode, deadline);
    }

    TrialResult run(const Selection& keep, const std::string& text, unsigned timeout) {
        Json report, signature;
        std::size_t pos = 0;
#ifdef __linux__
        if (settings.at) {
            pos = locate(keep, settings.at - 1);
            if (pos == keep.size()) return {};
            report = recovery_trial(text, pos + 1, settings.stage, timeout, settings.hook);
            if (report.at("status") == "timeout") throw TimedOut{};
            if (report.at("status") == "match") return {};
            if (report.at("status") != "mismatch")
                throw std::runtime_error("verifier failed: " + report.dump());
            signature = {{"kind", "recovery"}, {"stage", settings.stage},
                         {"check", report.at("check")}, {"fault", settings.fault}};
            // Absolute positions change during reduction. Preserve the signed
            // distance to the expected durable prefix for a watermark failure.
            if (report.at("check") == "recovered watermark mismatch")
                signature["offset"] = std::stoll(report.at("actual").get<std::string>()) -
                                      std::stoll(report.at("expected").get<std::string>());
        } else
#endif
        {
            report = comparison(text, timeout);
            if (report.at("status") == "match") return {};
            pos = decimal<std::size_t>(report.at("seq").get<std::string>(), "seq") - 1;
            signature = {{"kind", "comparison"}, {"candidate", settings.candidate},
                         {"mode", settings.mode}, {"difference", report.at("difference")}};
            if (!settings.adapter.empty()) {
                signature["rules"] = source.header.at("rules");
                // The first differing field may still be maker=30 after a
                // deletion changes the taker, price, size or a later fill.
                if (settings.mode != "aggregate") {
                    for (std::string side : {"reference", "candidate"}) {
                        const auto& view = report.at(side + "_view");
                        const auto& effects = settings.mode == "full" ? view.at("receipt") : view;
                        signature[side + "_trades"] = effects.at("trades");
                    }
                }
            }
        }
        signature["original_seq"] = keep.at(pos) + 1;
        signature["trigger"] = source.relationship(keep, pos);
        return {std::move(report), std::move(signature), pos};
    }
};

struct Reduction {
    const Source& source;
    const Search& cfg;
    const TrialResult& original;
    std::function<TrialResult(const Selection&, unsigned)> execute;
    Selection keep;
    Deadline deadline;
    unsigned attempts = 0;
    unsigned timeouts = 0;
    unsigned invalid = 0;
    unsigned drift = 0;
    bool exhausted = false;
    Json last_report = nullptr;

    bool attempt(const Selection& trial, TrialResult& observed) {
        auto remaining = std::chrono::duration_cast<Millis>(deadline - Clock::now()).count();
        if (attempts >= cfg.max_runs || remaining <= 0) {
            exhausted = true;
            return false;
        }
        ++attempts;
        try {
            observed = execute(trial, std::min<unsigned>(remaining, cfg.timeout_ms));
            if (Clock::now() >= deadline) {
                exhausted = true;
                return false;
            }
        } catch (const TimedOut&) {
            ++timeouts;
            return false;
        } catch (const std::runtime_error&) {
            if (cfg.adapter.empty()) throw;
            ++invalid;
            return false;
        }
        return true;
    }

    bool accept(Selection trial) {
        if (trial.empty() || locate(trial, original.position) == trial.size()) return false;
        TrialResult observed;
        if (!attempt(trial, observed) || observed.signature != original.signature) return false;
        if (!cfg.adapter.empty()) {
            // Confirm a promising deletion before committing it. Count this
            // process against the same search budget as any other trial.
            TrialResult repeated;
            if (!attempt(trial, repeated)) return false;
            if (repeated.report != observed.report) {
                ++drift;
                return false;
            }
        }
        if (!cfg.adapter.empty()) last_report = std::move(observed.report);
        keep = std::move(trial);
        return true;
    }

    void reduce() {
        if (original.position + 1 < keep.size())
            accept(Selection(keep.begin(), keep.begin() + original.position + 1));

        // Try progressively smaller contiguous blocks. Every accepted
        // deletion restarts partitioning against the new sequence.
        std::size_t partitions = 2;
        while (!exhausted && partitions < keep.size()) {
            auto width = (keep.size() + partitions - 1) / partitions;
            bool changed = false;
            for (std::size_t i = 0; !exhausted && i < keep.size(); i += width) {
                if (accept(source.remove(keep, i, i + width, true))) {
                    changed = true;
                    break;
                }
            }
            partitions = changed ? 2 : partitions * 2;
        }
        // Removing an event may make an earlier event removable. Start
        // again after each success before claiming a local minimum.
        for (std::size_t i = 0; !exhausted && i < keep.size();) {
            if (accept(source.remove(keep, i, i + 1, false))) i = 0;
            else ++i;
        }
        if (Clock::now() >= deadline || (!cfg.adapter.empty() && attempts >= cfg.max_runs))
            exhausted = true;
    }
};

void save(const std::filesystem::path& file, const std::string& text) {
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(file, std::ios::binary);
    out << text;
    out.close();
}
}  // namespace

int shrink(std::istream& input, std::ostream& output, Engine* candidate, const Search& cfg) {
    namespace fs = std::filesystem;
    const fs::path dir(cfg.directory);
    if (fs::exists(dir)) throw std::invalid_argument("reproduction directory already exists");
    Source source(input);
    if (cfg.at > source.rows.size()) throw std::invalid_argument("crash-at outside input");
    Selection all(source.rows.size());
    std::iota(all.begin(), all.end(), 0);
    Replay replay{source, cfg, candidate};
    const bool external = !cfg.adapter.empty();
    const auto fingerprint = external ? file_digest(cfg.adapter) : std::string{};
    auto original_text = source.render(all);
    TrialResult initial;
#ifdef __linux__
    try {
        initial = replay.run(all, original_text, cfg.timeout_ms);
    } catch (const Incompatible& e) {
        output << Json{{"status", "incomparable"}, {"reason", e.what()}}.dump() << '\n';
        return 1;
    }
#else
    initial = replay.run(all, original_text, cfg.timeout_ms);
#endif
    // A fuzz campaign already observed a specific failure. A peer that changed
    // between screening and reduction must not replace that witness.
    if (!cfg.expected_report.empty() && initial.report.dump() != cfg.expected_report) {
        output << "{\"status\":\"unstable\"}\n";
        return 1;
    }
    // compare_report stops at the first difference. Earlier rows necessarily
    // equalled the deterministic reference. Compare both complete final views
    // for repeats of the SAME input, even when the differing field is unchanged.
    const unsigned initial_runs = external ? (initial.signature.is_null() ? 3 : 13) : 1;
    for (unsigned n = 1; n < initial_runs; ++n) {
        auto again = replay.run(all, original_text, cfg.timeout_ms);
        if (again.report != initial.report) {
            output << Json{{"status", "unstable"}, {"attempt", n + 1}}.dump() << '\n';
            return 1;
        }
    }
    if (initial.signature.is_null()) {
        output << "{\"status\":\"no_failure\"}\n";
        return 1;
    }

    auto execute = [&](const Selection& keep, unsigned timeout) {
        return replay.run(keep, source.render(keep), timeout);
    };
    Reduction search{source, cfg, initial, execute, all, Clock::now() + Millis(cfg.budget_ms)};
    search.reduce();
    // Initial detection and this independent confirmation are mandatory
    // even with a zero search budget. Never export an unverified candidate.
    auto text = source.render(search.keep);
    if (external && replay.run(all, original_text, cfg.timeout_ms).report != initial.report)
        throw std::runtime_error("original observation changed during reduction");
    auto verified = replay.run(search.keep, text, cfg.timeout_ms);
    if (verified.signature != initial.signature)
        throw std::runtime_error("failure did not reproduce on final replay");
    if (external) {
        const auto& expected = search.last_report.is_null() ? initial.report : search.last_report;
        if (verified.report != expected || file_digest(cfg.adapter) != fingerprint)
            throw std::runtime_error("reduced observation or adapter changed during reduction");
    }

    std::string binary = (external || cfg.candidate == "indexed") && cfg.fault.empty()
                       ? "marketreplay" : "marketreplay_demo";
    std::string command = binary;
    if (cfg.at) {
        command += " verify-recovery --stage " + cfg.stage + " --crash-at " +
                   to_string(verified.position + 1);
        if (!cfg.fault.empty()) command += " --fault " + cfg.fault;
    } else if (external) {
        command += " compare --adapter \"${ADAPTER:?set ADAPTER}\" --mode " + cfg.mode +
                   " --batch-size " + to_string(cfg.batch) + " --timeout-ms " + to_string(cfg.timeout_ms);
    } else {
        command += " compare --reference reference --candidate " + cfg.candidate +
                   " --mode " + cfg.mode;
    }
    command += " --input input.jsonl";
    auto mapping = Json::array();
    for (auto index : search.keep) mapping.push_back(index + 1);
    auto classification = search.exhausted || search.timeouts || search.invalid || search.drift
                        ? "best_found" : "one_minimal";
    Json manifest{{"status", "reproduced"}, {"minimality", classification},
                  {"original_count", source.rows.size()}, {"reduced_count", search.keep.size()},
                  {"original_seq", mapping}, {"trigger_seq", verified.position + 1},
                  {"attempts", search.attempts}, {"timeouts", search.timeouts},
                  {"budget_exhausted", search.exhausted}, {"max_runs", cfg.max_runs},
                  {"budget_ms", cfg.budget_ms}, {"timeout_ms", cfg.timeout_ms},
                  {"signature", verified.signature}, {"replay", command},
                  {"compiler", MR_COMPILER}, {"level_cache", bool(MR_LEVEL_CACHE)},
                  {"reference_version", MARKETREPLAY_VERSION}, {"candidate_version", MARKETREPLAY_VERSION},
                  {"rules", Session::rules_version}, {"cpp", __cplusplus}};
#ifdef __linux__
    manifest["platform"] = "Linux";
    if (external) {
        manifest["candidate_version"] = nullptr;
        manifest["adapter"] = {{"sha256", fingerprint}, {"protocol", "1"}, {"batch_size", cfg.batch},
                               {"capabilities", replay.capabilities}, {"initial_runs", initial_runs},
                               {"original_rechecked", true}, {"reduced_rechecked", true}};
        manifest["invalid_trials"] = search.invalid;
        manifest["unstable_trials"] = search.drift;
    }
#elif defined(_WIN32)
    manifest["platform"] = "Windows";
#else
    manifest["platform"] = "other";
#endif
    if (!fs::create_directory(dir)) throw std::runtime_error("cannot create reproduction directory");
    save(dir / "input.jsonl", text);
    save(dir / "result.json", verified.report.dump(2) + "\n");
    save(dir / "README.md", "# MarketReplay reproduction\n\nUse version " MARKETREPLAY_VERSION
         " with " + binary + " on PATH. " +
         (external ? "Set ADAPTER to a trusted external executable matching the manifest SHA-256. "
                     "Check its dependencies separately. " : "") +
         "From this directory run\n\n```sh\n" + command +
         "\n```\n\nExpected exit 1. Compare the failure with result.json and the signature in manifest.json.\n");
    save(dir / "manifest.json", manifest.dump(2) + "\n");
    output << manifest.dump(2) << '\n';
    return 0;
}
}  // namespace marketreplay::cli
