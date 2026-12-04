// free signals: https://194-242-56-10.sslip.io/m/gh
#include "log.hpp"
#include "reader.hpp"

#include <sstream>

using namespace marketreplay;
using namespace marketreplay::cli;

namespace {
// A depth-only peer. All runs differ from the reference. The first two
// even share the same first differing field, but return different lots.
class Changing final : public Engine {
    std::unique_ptr<Engine> engine = make_indexed();
    Sequence current = 0;

  public:
    unsigned attempts = 0;
    bool earlier = false;

    Visibility visibility() const override { return {false, false, false, true, false}; }
    void reset() override {
        ++attempts;
        engine->reset();
        current = 0;
    }
    Receipt apply(Sequence seq, CommandId id, const Command& command) override {
        current = seq;
        return engine->apply(seq, id, command);
    }
    std::vector<PriceLevel> levels(Side side) const override {
        auto rows = engine->levels(side);
        if (side == Side::sell && !rows.empty()) {
            if (current == 3) rows.front().quantity = 10 + attempts % 2;
            if (earlier && attempts == 4 && current == 2) rows.front().quantity = 7;
        }
        return rows;
    }
    std::vector<OrderId> active_ids() const override { throw std::logic_error("no IDs"); }
    std::vector<Order> snapshot(Side) const override { throw std::logic_error("no queues"); }
};

void check(bool ok, const Json& report) {
    if (!ok) throw std::runtime_error(report.dump(2));
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    Explain cfg;
    cfg.executable = argv[0];
    cfg.path = argv[1];
    cfg.candidate = "changing";
    cfg.format = "json";
    cfg.required = "aggregate";
    cfg.recheck = 2;
    for (bool earlier : {false, true}) {
        Changing candidate;
        candidate.earlier = earlier;
        std::ostringstream out;
        auto rc = explain(out, &candidate, cfg);
        const auto report = Json::parse(out.str());
        const auto& result = report.at("modes").at("aggregate");
        const auto& summary = report.at("summary");
        check(rc == 1 && candidate.attempts == 5 && summary.at("status") == "unstable" &&
                  summary.at("first_difference").is_null() &&
                  summary.at("first_fill_difference").is_null() &&
                  summary.at("reduction_allowed") == false &&
                  summary.at("regression_analysis_allowed") == false,
              report);
        check(report.at("modes").at("full").at("status") == "incomparable" &&
                  report.at("repetitions").at("completed").at("full") == "0",
              report);
        const auto& drift = result.at("drift");
        check(drift.at("seq") == (earlier ? "2" : "3") &&
                  drift.at("seq") == result.at("through_seq") &&
                  drift.at("attempt") == (earlier ? "4" : "2"),
              report);
        check(drift.at("first_view").at("asks").at(0).at("quantity") == (earlier ? "18" : "11") &&
                  drift.at("other_view").at("asks").at(0).at("quantity") == (earlier ? "7" : "10"),
              report);
        const auto& runs = report.at("evidence").at("runs");
        check(runs.size() == 5 &&
                  result.at("frequencies").at(runs[0].at("views_sha256").get<std::string>()) == "3",
              report);
        for (const auto& run : runs) check(run.at("exit_code") == 1, report);
    }
}
