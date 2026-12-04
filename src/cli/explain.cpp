#include "digest.hpp"
#include "log.hpp"
#include "reader.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#endif

namespace marketreplay::cli {
namespace {
using std::to_string;
constexpr const char* modes[] = {"full", "trades", "aggregate"};

std::vector<std::string> parse_modes(std::string_view list) {
    std::vector<std::string> names;
    for (;;) {
        auto end = list.find(',');
        auto name = list.substr(0, end);
        if (std::find(std::begin(modes), std::end(modes), name) == std::end(modes) ||
            std::find(names.begin(), names.end(), name) != names.end())
            throw std::invalid_argument("expected distinct modes from full,trades,aggregate");
        names.emplace_back(name);
        if (end == list.npos) return names;
        list.remove_prefix(end + 1);
    }
}

Json coverage(const Explain& cfg) {
    if (cfg.repeat < 2 || cfg.repeat > 1000 || cfg.recheck > 1000)
        throw std::invalid_argument("expected repeat 2..1000 and recheck 0..1000");
    if (cfg.format != "json" && cfg.format != "markdown")
        throw std::invalid_argument("expected --format json|markdown");
    if (!cfg.batch || cfg.batch > 64 || !cfg.timeout_ms || cfg.timeout_ms > 60000)
        throw std::invalid_argument("expected batch-size 1..64 and timeout-ms 1..60000");
    Json plan = Json::object();
    for (const auto& mode : parse_modes(cfg.required)) plan[mode] = {{"required", true}};
    if (cfg.optional.empty()) {
        for (auto mode : modes)
            if (!plan.contains(mode)) plan[mode] = {{"required", false}};
    } else if (cfg.optional != "none") {
        for (const auto& mode : parse_modes(cfg.optional)) {
            if (plan.contains(mode)) throw std::invalid_argument("mode is also required: " + mode);
            plan[mode] = {{"required", false}};
        }
    }
    return plan;
}

// Snapshot the log once. An early mismatch must not hide a broken suffix,
// and a changed file must not masquerade as a change in the engine.
std::string snapshot(const std::string& path, Json& input) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot open input: " + path);
    std::string bytes(std::istreambuf_iterator<char>{file}, {});
    Digest hash;
    hash.add(bytes);
    input["sha256"] = hash.hex();
    std::istringstream stream(bytes);
    LogReader reader(stream);
    input.update(reader.header());
    Sequence count = 0;
    while (reader.next()) ++count;
    input["commands"] = to_string(count);
    return bytes;
}

void record_difference(Json& result, const Json& raw, const std::string& mode) {
    result["difference"] = raw.at("difference");
    for (auto side : {"reference", "candidate"}) {
        std::string key = side;
        const auto& view = raw.at(key + "_view");
        if (mode == "full") {
            result[key + "_asks"] = view.at("asks");
            result[key + "_bids"] = view.at("bids");
        }
        if (mode == "trades") {
            const auto& fills = view.at("trades");
            const auto& other =
                raw.at(key == "reference" ? "candidate_view" : "reference_view").at("trades");
            std::size_t i = 0;
            while (i < fills.size() && i < other.size() && fills[i] == other[i]) ++i;
            result[key + "_trade"] = i < fills.size() ? fills[i] : Json(nullptr);
        }
    }
}

void summarize(Json& report) {
    auto& summary = report["summary"];
    const auto& results = report.at("modes");
    Json gaps = Json::array();
    Json first = nullptr, fill = nullptr;
    std::string status = "match";
    constexpr std::string_view priority[] = {"match", "divergence", "unstable", "incomparable",
                                             "invalid"};
    auto rank = [&](std::string_view s) {
        return std::find(std::begin(priority), std::end(priority), s);
    };
    Sequence earliest = 0;
    // This fixed order also resolves ties. Compare numeric sequences, never JSON text.
    for (auto mode : modes) {
        if (!results.contains(mode)) {
            gaps.push_back(std::string(mode) + "_not_requested");
            continue;
        }
        const auto& result = results.at(mode);
        auto s = result.at("status").get<std::string>();
        if (s == "incomparable" || s == "invalid" || s == "unstable") {
            gaps.push_back(std::string(mode) + "_" + s);
            if (s == "incomparable" && !result.at("required").get<bool>()) continue;
        }
        if (rank(s) > rank(status)) status = s;
        if ((s == "divergence" || s == "unstable") &&
            result.at("through_seq") != report.at("input").at("commands"))
            gaps.push_back(std::string(mode) + "_suffix");
        if (s != "divergence") continue;
        auto seq = decimal<Sequence>(result.at("through_seq").get<std::string>(), "seq");
        Json pointer = {{"mode", mode}, {"seq", to_string(seq)}};
        if (!earliest || seq < earliest) {
            earliest = seq;
            first = pointer;
        }
        if (std::string_view(mode) == "trades" &&
            result.at("reference_trade") != result.at("candidate_trade"))
            fill = pointer;
    }
    if (status == "divergence")
        gaps.push_back("source_location");
    else {
        first = nullptr;
        fill = nullptr;
    }
    if (results.contains("aggregate") && results.at("aggregate").at("through_seq") != nullptr)
        gaps.push_back("maker_from_depth");
    summary = {{"status", status},
               {"reduction_allowed", status == "divergence"},
               {"regression_analysis_allowed", status == "divergence"},
               {"first_difference", first},
               {"first_fill_difference", fill},
               {"unknown", gaps}};
}

// Store the first pass on disk. Keeping every full book in RAM can cost
// quadratic space on a long stream of resting orders. Only witnesses survive.
class Baseline {
    struct Close {
        void operator()(std::FILE* file) const { std::fclose(file); }
    };
    std::unique_ptr<std::FILE, Close> file_;
    Sequence earliest_ = 0;

  public:
    Json drift = nullptr;

    void begin(unsigned attempt) {
        if (attempt == 1) {
#ifdef _WIN32
            // The CRT tmpfile can require write access to the drive root.
            wchar_t folder[MAX_PATH + 1], path[MAX_PATH + 1];
            auto n = GetTempPathW(MAX_PATH + 1, folder);
            if (n && n <= MAX_PATH && GetTempFileNameW(folder, L"mrp", 0, path)) {
                file_.reset(_wfopen(path, L"w+bD"));
                if (!file_) DeleteFileW(path);
            }
#else
            file_.reset(std::tmpfile());
#endif
            if (!file_) throw std::runtime_error("cannot create temporary observation file");
#ifdef __linux__
            // The adapter must not inherit the previous attempt's observations.
            if (fcntl(fileno(file_.get()), F_SETFD, FD_CLOEXEC) < 0)
                throw std::runtime_error("cannot isolate temporary observations");
#endif
        } else if (std::fseek(file_.get(), 0, SEEK_SET) != 0) {
            throw std::runtime_error("cannot rewind observations");
        }
    }

    void observe(unsigned attempt, const Observation& item, const std::string& bytes) {
        const auto seq = item.event.seq;
        auto* f = file_.get();
        std::size_t size = bytes.size();
        if (attempt == 1) {
            if (std::fwrite(&size, sizeof size, 1, f) != 1 ||
                std::fwrite(bytes.data(), 1, size, f) != size)
                throw std::runtime_error("cannot write observations");
            return;
        }
        // Once we have a witness, a later row cannot move the first drift
        // earlier. The next fresh run will still check the entire prefix.
        if (earliest_ && seq >= earliest_) return;
        if (std::fread(&size, sizeof size, 1, f) != 1)
            throw std::runtime_error("missing baseline observation");
        std::string first(size, '\0');
        if (std::fread(first.data(), 1, size, f) != size)
            throw std::runtime_error("cannot read observations");
        if (first == bytes) return;
        earliest_ = seq;
        drift = {{"seq", to_string(seq)},
                 {"first_attempt", "1"},
                 {"attempt", to_string(attempt)},
                 {"first_view", Json::parse(first)},
                 {"other_view", item.view}};
    }
};

void run_mode(const Explain& cfg, Engine* candidate, const std::string& mode,
              const std::string& bytes, Json& report, bool capture_trades,
              const CheckObservation& check) {
    auto& result = report["modes"][mode];
    auto& completed = report["repetitions"]["completed"][mode];
    completed = "0";
    result["through_seq"] = nullptr;
    auto& capabilities = report["setup"]["capabilities"];
    if (!capabilities.is_null() &&
        std::find(capabilities.begin(), capabilities.end(), mode) == capabilities.end()) {
        result["status"] = "incomparable";
        result["reason"] = "mode unavailable";
        return;
    }

    Baseline baseline;
    struct Occurrences {
        unsigned count = 0, first_attempt = 0;
    };
    std::map<std::string, Occurrences> frequencies;
    auto& runs = report["evidence"]["runs"];
    const auto first = runs.size();
    Sequence through = 0;
    unsigned limit = cfg.repeat;
    for (unsigned attempt = 1; attempt <= limit; ++attempt) {
        Json run = {{"mode", mode}, {"attempt", to_string(attempt)}};
#ifdef __linux__
        AdapterInfo info{capabilities};
#endif
        try {
            baseline.begin(attempt);
            std::istringstream stream(bytes);
            auto reference = make_reference();
            ViewSource source;
            if (candidate) source = engine_source(*candidate, mode);
#ifdef __linux__
            else
                source =
                    external_source(cfg.adapter, cfg.path, mode, cfg.batch, cfg.timeout_ms, &info);
#endif
            Digest trace;
            auto capture = [&](LogReader& reader) {
                auto item = source(reader);
                if (item) {
                    auto encoded = item->view.dump();
                    trace.add(encoded);
                    trace.add("\n");
                    baseline.observe(attempt, *item, encoded);
                    // Check the same observations as the differential pass, without
                    // launching a separate peer that might exhibit different behavior.
                    if (check && attempt == 1) check(*item);
                }
                return item;
            };
            Json last_match;
            const bool retain = capture_trades && mode == "trades" && attempt == 1;
            auto raw = compare_report(stream, *reference, capture, cfg.candidate, mode,
                                      Deadline::max(), retain ? &last_match : nullptr);
            bool diff = raw.at("status") == "divergence";
#ifdef __linux__
            if (!candidate) {
                if (capture_trades && diff) info.finish();
                capabilities = info.modes;
            }
#endif
            if (retain && (diff || !last_match.is_null())) {
                const auto& views = diff ? raw : last_match;
                result["observed"] = {{"seq", raw.at(diff ? "seq" : "commands")},
                                      {"reference", views.at("reference_view").at("trades")},
                                      {"candidate", views.at("candidate_view").at("trades")}};
            }
            const auto& end = raw.at(diff ? "seq" : "commands");
            auto last = decimal<Sequence>(end.get<std::string>(), "seq");
            through = attempt == 1 ? last : std::min(through, last);
            if (diff || !baseline.drift.is_null()) limit = cfg.repeat + cfg.recheck;
            completed = to_string(attempt);
            run["exit_code"] = diff ? 1 : 0;
            run["through_seq"] = end;
            auto digest = trace.hex();
            run["views_sha256"] = digest;
            // Large books can produce large raw reports. Link exact repeats
            // to the first occurrence within this mode.
            auto& seen = frequencies[digest];
            if (seen.count++ == 0) {
                seen.first_attempt = attempt;
                run["report"] = std::move(raw);
            } else {
                run["report_attempt"] = to_string(seen.first_attempt);
            }
        } catch (const std::exception& e) {
            result["reason"] = e.what();
#ifdef __linux__
            if (attempt == 1 && dynamic_cast<const Incompatible*>(&e)) {
                capabilities = info.modes;
                result["status"] = "incomparable";
                return;
            }
#endif
            result["status"] = "invalid";
            run["exit_code"] = 3;
            run["error"] = e.what();
            runs.push_back(std::move(run));
            return;
        }
        runs.push_back(std::move(run));
    }
    result["through_seq"] = to_string(through);
    for (const auto& [digest, seen] : frequencies)
        result["frequencies"][digest] = to_string(seen.count);
    const auto& raw = runs.at(first).at("report");
    if (!baseline.drift.is_null()) {
        result["status"] = "unstable";
        result["drift"] = std::move(baseline.drift);
    } else {
        result["status"] = raw.at("status");
        if (raw.at("status") == "divergence") record_difference(result, raw, mode);
    }
}

// Render from the same summary as JSON. No second pass over the input.
void markdown(std::ostream& out, const Json& report) {
    const auto& summary = report.at("summary");
    const auto& results = report.at("modes");
    auto text = [](const Json& j) { return j.is_string() ? j.get<std::string>() : j.dump(); };
    out << "# MarketReplay · " << text(summary.at("status")) << "\n\n";
    if (summary.at("status") == "unstable")
        out << "Candidate outputs changed. Suspend reduction and version attribution.\n\n";
    auto show = [&](const char* label, const Json& pointer, bool show_fill) {
        out << "**" << label << "** ";
        if (pointer.is_null()) {
            out << (summary.at("status") == "match" ? "None within coverage." : "Not established.")
                << "\n\n";
            return;
        }
        const auto& key = pointer.at("mode").get_ref<const std::string&>();
        const auto& item = results.at(key);
        const auto& diff = item.at("difference");
        out << "Command " << text(pointer.at("seq")) << " (" << key << ") · `"
            << text(diff.at("field")) << "` expected `" << diff.at("expected").dump() << "`, got `"
            << diff.at("actual").dump() << "`.\n\n";
        if (show_fill) {
            out << "Reference fill `" << item.at("reference_trade").dump() << "` · candidate fill `"
                << item.at("candidate_trade").dump() << "`\n\n";
        }
    };
    show("First visible difference", summary.at("first_difference"), false);
    show("First affected fill", summary.at("first_fill_difference"), true);
    out << "**Unknown or unobserved**";
    if (summary.at("unknown").empty()) out << " No gaps in the requested views.";
    for (const auto& gap : summary.at("unknown")) {
        if (gap == "maker_from_depth")
            out << " Depth totals cannot identify the maker.";
        else if (gap == "source_location")
            out << " The responsible code is unknown.";
        else
            out << " `" << text(gap) << "`";
    }
    out << "\n\n| Mode | Required | Status | Through | Completed |\n| --- | --- | --- | --- | --- "
           "|\n";
    for (auto mode : modes) {
        if (!results.contains(mode)) continue;
        const auto& item = results.at(mode);
        out << "| " << mode << " | " << (item.at("required").get<bool>() ? "yes" : "no") << " | "
            << text(item.at("status")) << " | " << text(item.at("through_seq")) << " | "
            << text(report.at("repetitions").at("completed").at(mode)) << " |\n";
    }
    out << "\n";
    if (report.contains("error")) out << "    " << report.at("error").dump() << "\n";
    for (const auto& [mode, item] : results.items()) {
        if (item.contains("drift")) {
            const auto& drift = item.at("drift");
            out << "**" << mode << " drift at command " << text(drift.at("seq"))
                << "**\n\n    Attempt 1 " << drift.at("first_view").dump() << "\n    Attempt "
                << text(drift.at("attempt")) << " " << drift.at("other_view").dump() << "\n\n";
        }
        if (item.contains("reason"))
            out << "    " << mode << " " << item.at("reason").dump() << "\n";
    }
    out << "\n## Verification context\n\n";
    for (auto key : {"input", "setup", "repetitions"})
        out << "    " << key << " " << report.at(key).dump() << "\n";
}

} // namespace

int verification_report(Json& report, Engine* candidate, const Explain& cfg, bool capture_trades,
                        const CheckObservation& check) {
    report = {{"schema", "verification-draft-1"},
              {"kind", "observation"},
              {"modes", coverage(cfg)},
              {"input", {{"path", cfg.path}}},
              {"evidence", {{"runs", Json::array()}}},
              {"repetitions",
               {{"initial_per_mode", to_string(cfg.repeat)},
                {"additional_on_difference", to_string(cfg.recheck)},
                {"completed", Json::object()}}}};
    auto& setup = report["setup"];
    setup = {{"version", MARKETREPLAY_VERSION},
             {"compiler", MR_COMPILER},
             {"level_cache", bool(MR_LEVEL_CACHE)},
             {"reference", "reference"},
             {"candidate", candidate ? cfg.candidate : cfg.adapter},
             {"batch_size", to_string(cfg.batch)},
             {"reset", true},
             {"durable", false},
             {"capabilities", nullptr},
             {"binary_sha256", nullptr}};
    if (candidate) {
        auto v = candidate->visibility();
        auto& supported = setup["capabilities"] = Json::array();
        if (v.queues && v.active_ids && v.trades && v.receipts) supported.push_back("full");
        if (v.trades) supported.push_back("trades");
        if (v.levels) supported.push_back("aggregate");
    }
#ifdef __linux__
    setup["platform"] = "linux";
    if (!candidate) {
        setup["protocol"] = "1";
        setup["timeout_ms"] = to_string(cfg.timeout_ms);
    }
    const std::string executable = "/proc/self/exe";
#elif defined(_WIN32)
    setup["platform"] = "windows";
    std::wstring executable(32768, L'\0');
    executable.resize(
        GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size())));
#else
    setup["platform"] = "other";
    auto& executable = cfg.executable;
#endif
    int code = 0;
    try {
        auto bytes = snapshot(cfg.path, report["input"]);
        // A campaign may run thousands of sessions in this one driver process.
        // Only cache the running image. External peers can change between launches.
        static const auto driver_sha = file_digest(executable);
        setup["binary_sha256"] = driver_sha;
        if (!candidate) setup["adapter_sha256"] = file_digest(cfg.adapter);
        // Negotiate required views first, so a trades-only adapter need not accept full.
        for (bool required : {true, false})
            for (auto mode : modes) {
                if (!report.at("modes").contains(mode) ||
                    report.at("modes").at(mode).at("required") != required)
                    continue;
                run_mode(cfg, candidate, mode, bytes, report, capture_trades, check);
            }
        summarize(report);
        const auto& status = report.at("summary").at("status");
        if (status == "invalid")
            code = 3;
        else if (status != "match")
            code = 1;
    } catch (const std::exception& e) {
        code = dynamic_cast<const InputError*>(&e) ? 2 : 3;
        report["modes"] = Json::object();
        report["error"] = {{"stage", "preflight"}, {"exit_code", code}, {"reason", e.what()}};
        report["summary"] = {{"status", "invalid"},
                             {"reduction_allowed", false},
                             {"regression_analysis_allowed", false},
                             {"first_difference", nullptr},
                             {"first_fill_difference", nullptr},
                             {"unknown", Json::array({"all_modes"})}};
    }
    return code;
}

int explain(std::ostream& out, Engine* candidate, const Explain& cfg) {
    Json report;
    int code = verification_report(report, candidate, cfg);
    if (cfg.format == "markdown")
        markdown(out, report);
    else
        out << report.dump(2) << '\n';
    return code;
}
} // namespace marketreplay::cli
