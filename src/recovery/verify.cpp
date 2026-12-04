// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "journal.hpp"
#include "log.hpp"
#include "reader.hpp"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <iostream>
#include <set>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace marketreplay::cli {
namespace {
using namespace recovery;
void require(bool ok, std::string_view message) {
    if (!ok) throw RecoveryMismatch(std::string(message));
}

struct Sandbox {
    Path path;
    bool temporary;
    explicit Sandbox(const std::string& requested) : path(requested), temporary(requested.empty()) {
        if (temporary) {
            auto pattern = (std::filesystem::temp_directory_path() / "marketreplay-XXXXXX").string();
            require(::mkdtemp(pattern.data()) != nullptr, "cannot create temporary directory");
            path = pattern;
        } else if (!std::filesystem::create_directory(path)) {
            throw std::invalid_argument("--dir must name a new directory");
        }
    }
    ~Sandbox() {
        if (!temporary) return;
        std::error_code ec;
        for (auto name : {"journal.wal", "snapshot.tmp", "snapshot.0", "snapshot.1"})
            std::filesystem::remove(path / name, ec);
        std::filesystem::remove(path, ec);
    }
};

void notify(int fd, char message) {
    while (::write(fd, &message, 1) != 1) {
        if (errno != EINTR) ::_exit(2);
    }
}

// With one request in flight, the nth byte 'A' acknowledges exactly seq n.
// At the selected boundary the child stops making progress until killed.
Sequence interrupt_writer(const Path& dir, const Json& header, const std::vector<Request>& rows,
                          Sequence at, std::string_view stage, Json* evidence) {
    int channel[2];
    const auto parent = ::getpid();
    if (::pipe(channel) != 0) throw std::runtime_error("pipe failed");
    auto pid = ::fork();
    if (pid < 0) {
        ::close(channel[0]);
        ::close(channel[1]);
        throw std::runtime_error("fork failed");
    }
    if (pid == 0) {
        ::close(channel[0]);
        // Do not leave a paused writer behind if the verifier itself dies.
        if (::prctl(PR_SET_PDEATHSIG, SIGKILL) != 0 || ::getppid() != parent) ::_exit(2);
        try {
            Writer writer(dir, header);
            Hook stop = [&](std::string_view phase) {
                // Only the selected command has a hook. Report completed boundaries
                // before pausing, so the parent never infers them from a missing ACK.
                if (evidence && phase == "after-sync") notify(channel[1], 'S');
                if (evidence && phase == "after-apply") notify(channel[1], 'P');
                if (phase != stage) return;
                notify(channel[1], '!');
                for (;;) ::pause();
            };
            for (const auto& row : rows) {
                if (evidence && row.seq == at) notify(channel[1], 'D');
                writer.deliver(row, row.seq == at ? stop : Hook{});
                notify(channel[1], 'A');
                if (row.seq == at) {
                    stop("after-ack");
                    writer.snapshot(1, stop);
                    break;
                }
                if (row.seq == at / 2) writer.snapshot(0);
            }
        } catch (const std::exception& e) {
            std::cerr << "writer: " << e.what() << '\n';
        }
        ::_exit(2);
    }

    ::close(channel[1]);
    Sequence acknowledged = 0;
    std::string observed;
    char marker = 0;
    for (;;) {
        auto n = ::read(channel[0], &marker, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n != 1 || marker == '!') break;
        if (marker == 'A') {
            ++acknowledged;
            if (evidence && acknowledged == at) observed += marker;
        } else if (evidence && (marker == 'D' || marker == 'S' || marker == 'P')) {
            observed += marker;
        } else {
            break;
        }
    }
    ::close(channel[0]);
    const bool killed = ::kill(pid, SIGKILL) == 0;
    int status = 0;
    pid_t waited;
    do { waited = ::waitpid(pid, &status, 0); } while (waited < 0 && errno == EINTR);
    if (marker != '!' || !killed || waited != pid || !WIFSIGNALED(status) ||
        WTERMSIG(status) != SIGKILL)
        throw std::runtime_error("writer failed before crash point, last ACK " +
                                 std::to_string(acknowledged));
    if (evidence) {
        require(!observed.empty() && std::string_view("DSPA").starts_with(observed),
                "unexpected writer event order");
        (*evidence)["before_crash"] = {{"submitted", true},
                                        {"wal_synced", observed.size() >= 2},
                                        {"applied", observed.size() >= 3},
                                        {"ack_received", observed.size() == 4}};
    }
    return acknowledged;
}

// A session label is fixed for the entire run. Sequence and fill index
// complete the trade ID. Never count cached reply rows as new executions.
using Trades = std::set<std::pair<Sequence, std::size_t>>;

Trades trade_ids(const Checkpoint& state) {
    Trades ids;
    for (const auto& [id, record] : state.history) {
        for (std::size_t i = 0; i < record.result.trades.size(); ++i)
            require(ids.emplace(record.result.sequence, i).second, "duplicate trade identity");
    }
    return ids;
}
}  // namespace

void inspect_recovery(std::ostream& output, const std::string& directory) {
    output << recovery::describe(recovery::recover(directory)).dump(2) << '\n';
}

Json recovery_experiment(std::istream& input, const std::string& directory,
                         Sequence at, std::string_view stage, FaultHook hook, Json* evidence) {
    if (std::find(std::begin(stages), std::end(stages), stage) == std::end(stages))
        throw std::invalid_argument("expected --stage before-write|mid-frame|after-sync|"
            "after-apply|after-ack|snapshot-write|before-rename|after-rename");
    LogReader reader(input);
    std::vector<Request> rows;
    while (const auto event = reader.next()) {
        rows.push_back({event->seq, event->id, event->command});
        if (evidence && event->seq == at) (*evidence)["command"] = event->row;
    }
    if (!at || at > rows.size()) throw std::invalid_argument("crash-at outside input");

    const Sequence durable = (stage == "before-write" || stage == "mid-frame") ? at - 1 : at;
    const bool acked = stage == "after-ack" || stage == "snapshot-write" ||
                       stage == "before-rename" || stage == "after-rename";
    auto control = make_recoverable();
    auto reference = make_reference();
    std::vector<Receipt> expected;
    Checkpoint prefix;
    for (const auto& r : rows) {
        auto receipt = control->apply(r.seq, r.id, r.command);
        require(receipt == reference->apply(r.seq, r.id, r.command), "control receipt mismatch");
        expected.push_back(std::move(receipt));
        if (r.seq == durable) prefix = control->checkpoint();
    }

    Sandbox dir(directory);
    auto ack = interrupt_writer(dir.path, reader.header(), rows, at, stage, evidence);
    if (hook) hook(dir.path.string());
    require(ack == (acked ? at : at - 1), "unexpected acknowledgement watermark");

    // This is the recovery barrier. No input or oracle values are passed
    // into recover(). A missing ACKed command is fatal before any retry.
    auto recovered = recovery::recover(dir.path);
    if (recovered.watermark != durable)
        throw RecoveryMismatch("recovered watermark mismatch", std::to_string(durable),
                               std::to_string(recovered.watermark));
    require(recovered.header == reader.header(), "recovered header mismatch");
    require(recovered.watermark >= ack, "lost acknowledged command");
    require(recovered.engine->checkpoint() == prefix, "recovered checkpoint mismatch");
    require((recovered.tail_bytes != 0) == (stage == "mid-frame"), "unexpected WAL tail");
    require(recovered.cutoff == (stage == "after-rename" ? at : at / 2),
            "unexpected snapshot selected");
    Json report = recovery::describe(recovered);
    if (evidence) {
        const auto& before = evidence->at("before_crash");
        require(before.at("wal_synced") == (recovered.watermark >= at) &&
                    before.at("applied") == (stage == "after-apply" || acked) &&
                    before.at("ack_received") == (ack >= at),
                "writer events disagree with recovery");
        (*evidence)["recovered_before_retry"] = recovered.watermark >= at;
        (*evidence)["retry"] = nullptr;
    }
    auto ids = trade_ids(prefix);
    std::size_t duplicates = 0;
    {
        Writer resumed(dir.path, std::move(recovered));
        for (std::size_t i = ack; i < rows.size(); ++i) {
            const auto& r = rows[i];
            auto actual = resumed.deliver(r);
            if (evidence && r.seq == at) {
                // A transport retry can itself carry a business-level retry.
                // Classify the WAL position separately from the cached command ID.
                (*evidence)["retry"] = {
                    {"position_already_recovered", evidence->at("recovered_before_retry")},
                    {"receipt", result(evidence->at("command"), actual)},
                    {"new_trades", trade_rows(actual.new_trades())},
                    {"newly_cancelled", std::to_string(actual.newly_cancelled())}};
            }
            if (r.seq <= durable) {
                require(actual.replayed && actual.result == expected[i].result &&
                        actual.new_trades().empty() && actual.newly_cancelled() == 0,
                        "redelivery repeated business effects");
            } else {
                require(actual == expected[i], "resumed receipt mismatch");
            }
            for (std::size_t j = 0; j < actual.new_trades().size(); ++j)
                if (!ids.emplace(actual.result.sequence, j).second) ++duplicates;
        }
        require(resumed.checkpoint() == control->checkpoint(), "final state mismatch");
    }
    const auto final = recovery::recover(dir.path);
    require(!final.tail_bytes && final.engine->checkpoint() == control->checkpoint(),
            "second recovery mismatch");
    for (auto side : {Side::buy, Side::sell})
        require(final.engine->snapshot(side) == reference->snapshot(side) &&
                final.engine->levels(side) == reference->levels(side), "final queues mismatch");
    require(final.engine->active_ids() == reference->active_ids(), "final active IDs mismatch");
    require(!duplicates && ids == trade_ids(control->checkpoint()), "trade identity mismatch");
    return Json{{"status", "match"}, {"stage", stage}, {"crash_at", at},
                {"acknowledged", ack}, {"recovered", std::move(report)},
                {"retried", ack < at}, {"duplicate_deliveries", durable - ack},
                {"duplicate_trades", duplicates}, {"trades", ids.size()},
                {"final_watermark", final.watermark}};
}

void verify_recovery(std::istream& input, std::ostream& output, std::string directory,
                     Sequence at, std::string_view stage, FaultHook hook) {
    output << recovery_experiment(input, directory, at, stage, hook, nullptr).dump(2) << '\n';
}
}  // namespace marketreplay::cli
