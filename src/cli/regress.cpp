// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "digest.hpp"
#include "log.hpp"
#include "reader.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace marketreplay::cli {
namespace {
namespace fs = std::filesystem;

void write_file(const fs::path& path, const std::string& text) {
    std::ofstream file;
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.open(path, std::ios::binary);
    file << text;
    file.close();
}

// A drift witness is not a stable first difference. Keep it in the raw report.
Json observation(const Json& report, const std::string& mode, const std::string& file) {
    const auto& setup = report.at("setup");
    const auto& status = report.at("summary").at("status");
    Json row = {{"status", status},
                {"report", file},
                {"adapter_sha256", setup.value("adapter_sha256", Json(nullptr))},
                {"completed", report.at("repetitions").at("completed").value(mode, "0")},
                {"through_seq", nullptr},
                {"difference", nullptr}};
    if (report.at("modes").contains(mode)) {
        const auto& view = report.at("modes").at(mode);
        row["through_seq"] = view.at("through_seq");
        if (view.contains("reason")) row["reason"] = view.at("reason");
        if (status == "divergence") row["difference"] = view.at("difference");
    } else {
        row["reason"] = report.at("error").at("reason");
    }
    return row;
}

std::string markdown(const Json& result) {
    std::ostringstream out;
    out << "# Cross-version check\n\n**" << result.at("status").get<std::string>() << "** · "
        << result.at("reason").get<std::string>() << "\n\n"
        << "Mode **" << result.at("mode").get<std::string>()
        << "** · [Saved input](input.jsonl)\n\n"
        << "| Peer | vs reference | Runs | Through | First difference |\n"
        << "| --- | --- | ---: | ---: | --- |\n";
    for (auto key : {"candidate", "baseline"}) {
        const auto& row = result.at(key);
        if (row.is_null()) {
            out << "| " << key << " | not run | 0 | - | - |\n";
            continue;
        }
        out << "| [" << key << "](" << key << ".json) | " << row.at("status").get<std::string>()
            << " | " << row.at("completed").get<std::string>() << " | ";
        if (row.at("through_seq").is_null())
            out << "-";
        else
            out << row.at("through_seq").get<std::string>();
        out << " | ";
        const auto& d = row.at("difference");
        if (d.is_null())
            out << "-";
        else
            out << d.at("field").get<std::string>() << " (expected " << d.at("expected")
                << ", observed " << d.at("actual") << ")";
        out << " |\n";
    }
    out << "\nEach peer stops at its own first difference. Review the raw reports, "
           "matching rules and adapter behavior before assigning a cause.\n";
    return out.str();
}
} // namespace

int regress(std::ostream& out, Explain cfg, const std::string& baseline,
            const std::string& directory) {
    fs::path root(directory);
    if (!fs::is_regular_file(cfg.path))
        throw std::invalid_argument("expected a regular input file");
    if (!fs::create_directory(root))
        throw std::invalid_argument("regress requires a new directory");

    // Neither peer can switch the other to a newly generated source log.
    const auto input = root / "input.jsonl";
    fs::copy_file(cfg.path, input);
    cfg.path = input.string();
    const auto sha = file_digest(input);
    const auto& mode = cfg.required;
    Json result = {{"schema", "regression-1"}, {"mode", mode},
                   {"input_sha256", sha},      {"candidate", nullptr},
                   {"baseline", nullptr},      {"same_first_report", nullptr}};
    auto finish = [&](int code, const std::string& status, const std::string& reason) {
        result["status"] = status;
        result["reason"] = reason;
        auto text = result.dump(2) + '\n';
        write_file(root / "summary.md", markdown(result));
        write_file(root / "summary.json", text);
        out << text;
        return code;
    };

    Json candidate, previous;
    for (std::string role : {"candidate", "baseline"}) {
        bool old = role == "baseline";
        auto& report = old ? previous : candidate;
        if (old) cfg.adapter = baseline;
        // Require a clean adapter shutdown even on an early mismatch.
        const int code = verification_report(report, nullptr, cfg, true);
        report["input"]["path"] = "input.jsonl";
        const auto file = role + ".json";
        write_file(root / file, report.dump(2) + '\n');
        result[role] = observation(report, mode, file);
        const auto& status = report.at("summary").at("status");
        if (status == "invalid")
            return finish(code, "invalid", "Verification failed for " + role + ".");
        if (report.at("input").at("sha256") != sha || file_digest(input) != sha ||
            report.at("setup").at("adapter_sha256") != file_digest(cfg.adapter))
            return finish(3, "invalid", "Saved input or " + role + " executable changed.");
        if (status == "incomparable" || status == "unstable")
            return finish(1, status.get<std::string>(),
                          "Cannot attribute this difference. Check the " + role + " report.");
        if (!old && status == "match")
            return finish(0, "candidate_match", "The candidate matched. Baseline skipped.");
        if (!old && !report.at("summary").at("regression_analysis_allowed").get<bool>())
            return finish(1, "inconclusive", "No stable candidate difference.");
    }

    // Both verification passes share the same driver, input, mode and settings.
    // Capabilities outside that mode may legitimately differ between builds.
    const auto& current = result.at("candidate");
    const auto& old = result.at("baseline");
    if (old.at("status") == "match") {
        if (current.at("adapter_sha256") == old.at("adapter_sha256"))
            return finish(1, "inconclusive",
                          "Identical adapter bytes produced different results across roles.");
        return finish(1, "candidate_regression",
                      "Only the candidate differs. Confirm the cause independently.");
    }
    // Matching field names alone can hide different makers, triggers or receipts.
    auto first = [](const Json& report) -> const Json& {
        return report.at("evidence").at("runs").front().at("report");
    };
    const bool same = first(candidate) == first(previous);
    result["same_first_report"] = same;
    return finish(1, "both_diverge",
                  same ? "Both versions show the same first difference against the reference."
                       : "Both versions differ from the reference. Their first reports differ.");
}
} // namespace marketreplay::cli
