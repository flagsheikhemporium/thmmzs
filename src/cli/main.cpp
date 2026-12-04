// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "log.hpp"
#include "reader.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <algorithm>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#ifdef MARKETREPLAY_TEST_FAULTS
namespace marketreplay {
std::unique_ptr<Engine> make_faulty(std::string_view fault);
}
#endif

namespace {
using namespace marketreplay::cli;

constexpr auto usage =
    "MarketReplay " MARKETREPLAY_VERSION " | offline matching engine verification\n"
    "marketreplay --help | --version [--json]\n"
    "marketreplay fuzz --dir NEW_DIR [--seed N] [--scenarios N] [--max-events N] "
    "[--profile limit|retry] [--mode full|trades] [--candidate indexed] [--shrink]\n"
    "marketreplay feed --input FILE [--drop-at N] [--output FILE]\n"
#ifdef __linux__
    "Linux: compare, explain, replay (max speed) and feed also accept --adapter PATH "
    "[--batch-size 1..64] [--timeout-ms N] instead of a built-in engine\n"
    "marketreplay matrix --input FILE [--at all|N,...] [--stages all|NAME,...] "
    "[--seed N] [--repeat N] [--timeout-ms N]\n"
    "marketreplay verify-recovery --input FILE --crash-at N --stage NAME [--dir NEW_DIR]\n"
    "marketreplay inspect-recovery --dir DIR\n"
    "marketreplay explain-recovery --input FILE --dir NEW_DIR --crash-at N --stage NAME\n"
    "marketreplay explain-recovery --input FILE --dir NEW_DIR --adapter PATH "
    "[--mode full|trades] [--timeout-ms N]\n"
#endif
    "marketreplay shrink --input FILE --dir NEW_DIR [--candidate NAME] [--mode MODE] "
    "[--max-runs N] [--budget-ms N] [--timeout-ms N]\n"
#ifdef __linux__
    "marketreplay shrink --input FILE --dir NEW_DIR --crash-at N --stage NAME\n"
    "marketreplay shrink --input FILE --dir NEW_DIR --adapter PATH [--mode MODE] "
    "[--batch-size 1..64] [--max-runs N] [--budget-ms N] [--timeout-ms N]\n"
#endif
    "marketreplay compare --input FILE [--reference reference] [--candidate indexed] "
    "[--mode full|trades|aggregate] [--output FILE]\n"
    "marketreplay explain --input FILE [--candidate indexed] [--required full,trades] "
    "[--optional aggregate|none] [--repeat N] [--recheck N] [--format json|markdown] "
    "[--output FILE]\n"
    "marketreplay probe --input FILE --source synthetic|historical --dir NEW_DIR "
    "[--candidate indexed] [--repeat N] [--recheck N]\n"
#ifdef __linux__
    "Linux: probe also accepts --adapter PATH [--timeout-ms N] at batch size 1\n"
    "Linux: fuzz accepts --adapter PATH [--timeout-ms N] instead of --candidate\n"
    "marketreplay regress --input FILE --adapter CANDIDATE --baseline BASELINE "
    "--mode full|trades|aggregate --dir NEW_DIR [--repeat N] [--recheck N] "
    "[--batch-size 1..64] [--timeout-ms N]\n"
#endif
    "marketreplay replay --input FILE [--engine reference] [--speed max|N] [--output FILE]\n"
    "marketreplay generate --scenario fifo|sweep|cancel|retry [--seed N] [--rounds N] [--output "
    "FILE]\n";

std::unique_ptr<marketreplay::Engine> make_candidate(const std::string& name) {
    if (name == "indexed") return marketreplay::make_indexed();
#ifdef MARKETREPLAY_TEST_FAULTS
    if (name == "faulty-fifo" || name == "faulty-price" || name == "faulty-index")
        return marketreplay::make_faulty(std::string_view(name).substr(7));
#endif
    throw std::invalid_argument("unknown candidate engine: " + name);
}

int run(int argc, char** argv) {
    const std::string_view action = argv[1];
    std::map<std::string, std::string> options;
    bool reduce = false;
    for (int i = 2; i < argc;) {
        if (action == "fuzz" && std::string_view(argv[i]) == "--shrink") {
            if (reduce) throw std::invalid_argument("duplicate --shrink");
            reduce = true;
            ++i;
            continue;
        }
        if (i + 1 == argc || !std::string_view(argv[i]).starts_with("--") ||
            !*argv[i+1] || std::string_view(argv[i+1]).starts_with("--"))
            throw std::invalid_argument("expected --option value");
        if (!options.emplace(argv[i], argv[i+1]).second)
            throw std::invalid_argument("duplicate option: " + std::string(argv[i]));
        i += 2;
    }
    // Consume recognized options so output() can reject leftovers before
    // creating a file, including flags meant for the other subcommand.
    auto take = [&](std::string key, std::string fallback) {
        auto node = options.extract(key);
        return node.empty() ? fallback : node.mapped();
    };
    auto path = take("--output", "");
    std::ofstream file;
    auto output = [&]() -> std::ostream& {
        if (!options.empty()) throw std::invalid_argument("unknown option: " + options.begin()->first);
        if (path.empty()) return std::cout;
        if (std::filesystem::exists(std::filesystem::symlink_status(path)))
            throw std::invalid_argument("output already exists: " + path);
        file.exceptions(std::ios::failbit | std::ios::badbit);
        file.open(path, std::ios::binary);
        return file;
    };

    auto adapter = [&](std::string_view mode, const std::string& source) -> ViewSource {
#ifdef __linux__
        if (options.contains("--adapter")) {
            auto executable = take("--adapter", "");
            auto batch = decimal<unsigned>(take("--batch-size", "1"), "batch-size");
            auto timeout = decimal<unsigned>(take("--timeout-ms", "5000"), "timeout-ms");
            return external_source(executable, source, std::string(mode), batch, timeout);
        }
#else
        (void)mode;
        (void)source;
#endif
        return {};
    };

    int status = 0;
    Search search;
    if (action == "shrink" || action == "matrix") {
        search.timeout_ms = decimal<unsigned>(take("--timeout-ms", "5000"), "timeout-ms");
        if (!search.timeout_ms) throw std::invalid_argument("timeout-ms must be positive");
    }
#if defined(__linux__) && defined(MARKETREPLAY_TEST_FAULTS)
    if (action == "matrix" || action == "verify-recovery" ||
        (action == "shrink" && options.contains("--stage"))) {
        search.fault = take("--fault", "");
        if (search.fault == "truncate") {
            // Only touch the isolated writer's newly created WAL, after it exits.
            search.hook = [](const std::string& dir) {
                auto wal = std::filesystem::path(dir) / "journal.wal";
                std::filesystem::resize_file(wal, std::filesystem::file_size(wal) - 1);
            };
        } else if (search.fault == "stall" && action == "matrix") {
            search.hook = [](const std::string&) {
                std::this_thread::sleep_for(std::chrono::seconds(30));
            };
        } else if (!search.fault.empty()) throw std::invalid_argument("unknown test fault");
    }
#endif
    if (action == "shrink") {
        search.directory = take("--dir", "");
        if (search.directory.empty()) throw std::invalid_argument("missing --dir");
        search.max_runs = decimal<unsigned>(take("--max-runs", "200"), "max-runs");
        search.budget_ms = decimal<unsigned>(take("--budget-ms", "30000"), "budget-ms");
        std::unique_ptr<marketreplay::Engine> candidate;
        search.candidate = "indexed";
#ifdef __linux__
        if (options.contains("--stage") || options.contains("--crash-at")) {
            search.stage = take("--stage", "");
            if (std::find(std::begin(stages), std::end(stages), search.stage) == std::end(stages))
                throw std::invalid_argument("unknown recovery stage");
            search.at = decimal<marketreplay::Sequence>(take("--crash-at", ""), "crash-at");
            if (!search.at) throw std::invalid_argument("crash-at must be positive");
        } else if (options.contains("--adapter")) {
            search.adapter = take("--adapter", "");
            search.candidate = "external";
            search.mode = take("--mode", "full");
            search.batch = decimal<unsigned>(take("--batch-size", "1"), "batch-size");
            if (!search.batch || search.batch > 64 || search.timeout_ms > 60000)
                throw std::invalid_argument("expected batch-size 1..64 and timeout-ms 1..60000");
        } else
#endif
        {
            search.candidate = take("--candidate", "indexed");
            search.mode = take("--mode", "full");
            candidate = make_candidate(search.candidate);
        }
        if (!search.at && search.mode != "full" && search.mode != "trades" && search.mode != "aggregate")
            throw std::invalid_argument("expected --mode full|trades|aggregate");
        std::ifstream input(take("--input", ""), std::ios::binary);
        if (!input) throw std::invalid_argument("cannot open input");
        status = shrink(input, output(), candidate.get(), search);
    } else
#ifdef __linux__
    if (action == "matrix") {
        auto points = take("--at", "all");
        auto phases = take("--stages", "all");
        auto repeat = decimal<unsigned>(take("--repeat", "1"), "repeat");
        auto seed = decimal<std::uint64_t>(take("--seed", "42"), "seed");
        std::ifstream input(take("--input", ""), std::ios::binary);
        if (!input) throw std::invalid_argument("cannot open input");
        status = matrix(input, output(), points, phases, repeat, seed, search);
    } else if (action == "regress") {
        Explain cfg;
        cfg.path = take("--input", "");
        cfg.adapter = take("--adapter", "");
        cfg.candidate = "external";
        cfg.required = take("--mode", "");
        cfg.optional = "none";
        cfg.format = "json";
        cfg.batch = decimal<unsigned>(take("--batch-size", "1"), "batch-size");
        cfg.timeout_ms = decimal<unsigned>(take("--timeout-ms", "5000"), "timeout-ms");
        cfg.repeat = decimal<unsigned>(take("--repeat", "3"), "repeat");
        cfg.recheck = decimal<unsigned>(take("--recheck", "10"), "recheck");
        auto baseline = take("--baseline", "");
        auto directory = take("--dir", "");
        if (cfg.path.empty() || cfg.adapter.empty() || baseline.empty() || directory.empty())
            throw std::invalid_argument("regress requires --input, --adapter, --baseline and --dir");
        if (cfg.required != "full" && cfg.required != "trades" && cfg.required != "aggregate")
            throw std::invalid_argument("expected --mode full|trades|aggregate");
        status = regress(output(), cfg, baseline, directory);
    } else if (action == "explain-recovery") {
        Explain cfg;
        cfg.path = take("--input", "");
        auto dir = take("--dir", "");
        if (cfg.path.empty() || dir.empty())
            throw std::invalid_argument("expected --input and --dir");
        marketreplay::Sequence at = 0;
        std::string stage;
        if (options.contains("--adapter")) {
            cfg.adapter = take("--adapter", "");
            cfg.required = take("--mode", "full");
            cfg.timeout_ms = decimal<unsigned>(take("--timeout-ms", "5000"), "timeout-ms");
            if (cfg.required != "full" && cfg.required != "trades")
                throw std::invalid_argument("expected --mode full|trades");
            if (!cfg.timeout_ms || cfg.timeout_ms > 60000)
                throw std::invalid_argument("expected timeout-ms 1..60000");
        } else {
            at = decimal<marketreplay::Sequence>(take("--crash-at", ""), "crash-at");
            stage = take("--stage", "");
            if (!at || std::find(std::begin(stages), std::end(stages), stage) == std::end(stages))
                throw std::invalid_argument("expected a positive crash position and valid stage");
        }
        status = explain_recovery(output(), cfg, dir, at, stage);
    } else if (action == "verify-recovery") {
        auto source = take("--input", "");
        auto dir = take("--dir", "");
        auto stage = take("--stage", "");
        auto seq = decimal<marketreplay::Sequence>(take("--crash-at", ""), "crash-at");
        std::ifstream input(source, std::ios::binary);
        if (!input) throw std::invalid_argument("cannot open input: " + source);
        verify_recovery(input, output(), dir, seq, stage, search.hook);
    } else if (action == "inspect-recovery") {
        auto dir = take("--dir", "");
        if (dir.empty()) throw std::invalid_argument("missing --dir");
        inspect_recovery(output(), dir);
    } else
#endif
        if (action == "feed") {
        auto source = take("--input", "");
        auto drop = decimal<marketreplay::Sequence>(take("--drop-at", "0"), "drop-at");
        std::ifstream input(source, std::ios::binary);
        if (!input) throw std::invalid_argument("cannot open input");
        auto next = adapter("aggregate", source);
        feed(input, output(), drop, std::move(next));
    } else if (action == "fuzz") {
        Campaign campaign;
        campaign.directory = take("--dir", "");
        campaign.profile = take("--profile", "limit");
        campaign.seed = decimal<std::uint64_t>(take("--seed", "42"), "seed");
        campaign.scenarios = decimal<unsigned>(take("--scenarios", "10"), "scenarios");
        campaign.max_events = decimal<unsigned>(take("--max-events", "32"), "max-events");
        campaign.reduce = reduce;
        Explain cfg;
        cfg.required = take("--mode", "full");
        cfg.optional = "none";
        cfg.format = "json";
        cfg.executable = argv[0];
        std::unique_ptr<marketreplay::Engine> candidate;
#ifdef __linux__
        if (options.contains("--adapter")) {
            cfg.adapter = take("--adapter", "");
            cfg.timeout_ms = decimal<unsigned>(take("--timeout-ms", "5000"), "timeout-ms");
            cfg.candidate = "external";
        } else
#endif
        {
            cfg.candidate = take("--candidate", "indexed");
            candidate = make_candidate(cfg.candidate);
        }
        status = fuzz(output(), candidate.get(), cfg, campaign);
    } else if (action == "explain" || action == "probe") {
        Explain cfg;
        cfg.path = take("--input", "");
        if (cfg.path.empty()) throw std::invalid_argument("missing --input");
        cfg.executable = argv[0];
        if (action == "explain") {
            cfg.required = take("--required", "full,trades");
            cfg.optional = take("--optional", "");
            cfg.format = take("--format", "json");
        } else {
            cfg.required = "trades";
            cfg.format = "json";
        }
        cfg.repeat = decimal<unsigned>(take("--repeat", "3"), "repeat");
        cfg.recheck = decimal<unsigned>(take("--recheck", "10"), "recheck");
        std::unique_ptr<marketreplay::Engine> candidate;
#ifdef __linux__
        cfg.adapter = take("--adapter", "");
        if (!cfg.adapter.empty()) {
            cfg.batch = decimal<unsigned>(take("--batch-size", "1"), "batch-size");
            cfg.timeout_ms = decimal<unsigned>(take("--timeout-ms", "5000"), "timeout-ms");
            cfg.candidate = "external";
        } else
#endif
        {
            cfg.candidate = take("--candidate", "indexed");
            candidate = make_candidate(cfg.candidate);
        }
        if (action == "probe") {
            auto directory = take("--dir", "");
            auto source = take("--source", "");
            if (directory.empty()) throw std::invalid_argument("missing --dir");
            if (source != "synthetic" && source != "historical")
                throw std::invalid_argument("expected --source synthetic|historical");
            if (cfg.batch != 1) throw std::invalid_argument("probe requires batch-size 1");
            status = probe(output(), candidate.get(), cfg, directory, source);
        } else {
            status = explain(output(), candidate.get(), cfg);
        }
    } else if (action == "compare") {
        if (take("--reference", "reference") != "reference")
            throw std::invalid_argument("unknown reference engine");
        auto mode = take("--mode", "full");
        if (mode != "full" && mode != "trades" && mode != "aggregate")
            throw std::invalid_argument("expected --mode full|trades|aggregate");
        auto reference = marketreplay::make_reference();
        auto source = take("--input", "");
        if (source.empty()) throw std::invalid_argument("missing --input");
        std::ifstream input(source, std::ios::binary);
        if (!input) throw std::runtime_error("cannot open input: " + source);
        if (auto next = adapter(mode, source)) {
            status = compare_views(input, output(), *reference, std::move(next), "external", mode,
                                   Deadline::max());
        } else {
            auto name = take("--candidate", "indexed");
            auto candidate = make_candidate(name);
            status = compare(input, output(), *reference, *candidate, name, mode);
        }
    } else if (action == "replay") {
        auto speed = take("--speed", "max");
        auto factor = speed == "max" ? 0 : decimal<std::uint64_t>(speed, "speed");
        if (speed != "max" && !factor) throw std::invalid_argument("speed must be positive");
        auto source = take("--input", "");
        if (source.empty()) throw std::invalid_argument("missing --input");
        std::ifstream input(source, std::ios::binary);
        if (!input) throw std::invalid_argument("cannot open input: " + source);
        if (auto next = adapter("full", source)) {
            if (factor) throw std::invalid_argument("external replay requires --speed max");
            replay_views(input, output(), std::move(next));
        } else {
            if (take("--engine", "reference") != "reference")
                throw std::invalid_argument("only --engine reference is supported");
            replay(input, output(), factor);
        }
    } else if (action == "generate") {
        auto scenario = take("--scenario", "");
        if (scenario != "fifo" && scenario != "sweep" && scenario != "cancel" && scenario != "retry")
            throw std::invalid_argument("expected --scenario fifo|sweep|cancel|retry");
        auto seed = decimal<std::uint64_t>(take("--seed", "1"), "seed");
        auto rounds = decimal<std::uint64_t>(take("--rounds", "1"), "rounds");
        if (!rounds || rounds > 1'000'000)
            throw std::invalid_argument("rounds must be in 1..1000000");
        generate(output(), scenario, seed, rounds);
    } else {
        throw std::invalid_argument(usage);
    }
    if (file.is_open()) file.close();
    else std::cout.flush();
    return status;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2 || (argc == 2 && std::string_view(argv[1]) == "--help")) {
        std::cout << usage;
        return argc < 2 ? 2 : 0;
    }
#ifdef _WIN32
    // Keep redirected stdout byte-identical to --output for fingerprinting.
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    const std::string_view action = argv[1];
    if (action == "--version") {
        if (argc == 2) {
            std::cout << "MarketReplay " MARKETREPLAY_VERSION "\n";
        } else if (argc == 3 && std::string_view(argv[2]) == "--json") {
            // The release, file format and matching rules evolve independently.
            Json versions{{"version", MARKETREPLAY_VERSION},
                          {"format", "1"},
                          {"rules", marketreplay::Session::rules_version},
                          {"adapter_protocol", nullptr}};
#ifdef __linux__
            versions["adapter_protocol"] = "1";
#endif
            std::cout << versions.dump() << '\n';
        } else {
            std::cerr << "usage: marketreplay --version [--json]\n";
            return 2;
        }
        return std::cout ? 0 : 1;
    }
    if (action != "compare" && action != "explain" && action != "probe" && action != "matrix" &&
#ifdef __linux__
        action != "regress" && action != "explain-recovery" &&
#endif
        action != "fuzz" && action != "shrink" && action != "feed" && action != "replay" && action != "generate" &&
        action != "verify-recovery" && action != "inspect-recovery") {
        std::cerr << usage;
        return 2;
    }
    const bool comparing = action == "compare" || action == "explain" || action == "probe" ||
                           action == "matrix" || action == "shrink" || action == "regress" ||
                           action == "fuzz" || action == "explain-recovery";
    try {
        std::cout.exceptions(std::ios::failbit | std::ios::badbit);
        return run(argc, argv);
    } catch (const std::invalid_argument& e) {
        std::cerr << "marketreplay: " << e.what() << '\n';
        return comparing ? 2 : 1;
#ifdef __linux__
    } catch (const RecoveryMismatch& e) {
        std::cerr << "marketreplay: " << e.what() << ", expected " << e.expected
                  << ", observed " << e.actual << '\n';
        return 1;
#endif
    } catch (const std::exception& e) {
        std::cerr << "marketreplay: " << e.what() << '\n';
        return comparing ? 3 : 1;
    }
}
