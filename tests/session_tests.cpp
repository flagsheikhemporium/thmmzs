// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "marketreplay/session.hpp"

#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <string_view>

namespace {
using namespace marketreplay;
using enum Side;
using enum Outcome;
using Orders = std::vector<Order>;
using Trades = std::vector<Trade>;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void lifecycle() {
    Session s;
    const Order a{1, sell, 100, 10};
    const Order b{2, buy, 101, 4};
    const auto posted = s.process(1, 10, a);
    check(posted.result == Result{1, accepted, {}, 10}, "posted");
    check(s.status(1)->state() == OrderState::open, "open");
    const auto filled = s.process(2, 20, b);
    check(filled.result.trades == Trades{{1, 2, 100, 4}} && filled.new_trades().size() == 1,
          "maker price");
    check(s.status(1)->state() == OrderState::partially_filled, "partial maker");
    check(s.status(2)->state() == OrderState::filled, "filled taker");
    const auto cancelled = s.process(3, 30, Cancel{1});
    check(cancelled.result == Result{3, accepted, {}, 0, 6} &&
          cancelled.newly_cancelled() == 6, "cancel residual");
    const auto retry = s.process(4, 30, Cancel{1});
    check(retry.replayed && retry.result == cancelled.result &&
          retry.newly_cancelled() == 0, "retry cancelled twice");
    check(s.process(5, 31, Cancel{1}).result.outcome == already_cancelled, "second cancel");
    check(s.process(6, 32, Cancel{2}).result.outcome == already_filled, "cancel fill");
    check(s.process(7, 33, a).result.outcome == duplicate_order, "reuse cancelled ID");
    check(s.process(8, 34, b).result.outcome == duplicate_order, "reuse filled ID");
    check(s.process(9, 10, a).result == posted.result, "original result changed");
    const auto duplicate = s.process(10, 20, b);
    check(duplicate.replayed && duplicate.result == filled.result &&
          duplicate.new_trades().empty(), "duplicate trade");
    check(s.status(1) == OrderStatus{a, 4, 6} && s.status(1)->state() == OrderState::cancelled,
          "maker conservation");
    check(s.book().snapshot(sell).empty() && s.book().snapshot(buy).empty(), "empty final book");
}

void queue() {
    for (const auto side : {buy, sell}) {
        for (OrderId removed : {1, 2, 3}) {
            Session s;
            Orders expected;
            Trades fills;
            for (OrderId i = 1; i <= 3; ++i) {
                Order order{i, side, 10, 2};
                check(s.process(i, i, order).result.outcome == accepted, "rest");
                if (i != removed) {
                    expected.push_back(order);
                    fills.push_back({i, 4, 10, 2});
                }
            }
            check(s.process(4, 4, Cancel{removed}).newly_cancelled() == 2, "remove");
            check(s.book().snapshot(side) == expected, "survivor order");
            check(s.process(5, 5, Order{4, side == buy ? sell : buy, 10, 4}).result.trades ==
                  fills, "survivors must fill in order");
            check(s.book().snapshot(side).empty(), "empty level");
        }
    }
}

void identities() {
    Session s;
    const auto unknown = s.process(1, 1, Cancel{9});
    check(unknown.result.outcome == unknown_order && !s.status(9), "unknown");
    Order a{9, buy, 10, 4};
    check(s.process(2, 2, a).result.outcome == accepted, "post");
    const auto retry = s.process(3, 1, Cancel{9});
    check(retry.replayed && retry.result == unknown.result, "rejection must be stable");
    check(s.process(4, 2, Cancel{9}).result.outcome == command_conflict, "operation conflict");
    check(s.process(5, 2, Order{9, buy, 11, 4}).result.outcome == command_conflict,
          "price conflict");
    check(s.process(6, 2, a).replayed, "conflict overwrote original");
    check(s.process(7, 3, a).result.outcome == duplicate_order, "active ID reused");
    check(s.book().snapshot(buy) == Orders{a}, "rejections changed order");
    for (Sequence bad : {7, 9, 0}) {
        try {
            (void)s.process(bad, 4, Cancel{9});
            check(false, "bad sequence accepted");
        } catch (const std::invalid_argument&) {
            check(s.watermark() == 7 && s.status(9)->remaining() == 4, "bad sequence mutated state");
        }
    }
    check(s.process(8, 4, Cancel{9}).newly_cancelled() == 4, "resume after bad sequence");
}

void limits() {
    Session s;
    constexpr auto max = std::numeric_limits<Quantity>::max();
    Sequence n = 0;
    for (Order order : Orders{{1, sell, 0, 2}, {1, sell, -1, 1}, {1, buy, 1, 0},
                              {1, buy, 1, -1}, {1, static_cast<Side>(-1), 1, 1}}) {
        ++n;
        check(s.process(n, n, order).result.outcome == invalid_order, "invalid input");
        check(!s.status(1), "invalid order consumed ID");
    }
    check(s.process(6, 6, Order{1, sell, max, max}).result.remaining == max, "max values");
    check(s.book().total_quantity(sell) == max, "max sum");
    check(s.process(7, 7, Order{2, sell, max, 1}).result.remaining == 1, "extra lot");
    check(!s.book().total_quantity(sell), "side sum overflow");
    const auto execution = s.process(8, 8, Order{3, buy, max, max});
    check(execution.result.trades == Trades{{1, 3, max, max}}, "exact max fill");
    check(!execution.result.trades.front().notional(), "product overflow");
    check(Trade{2, 4, max, 1}.notional() == max, "max product");
    check(s.book().total_quantity(sell) == 1, "sum after fill");
}

void deterministic() {
    auto run = [] {
        Session s;
        std::vector<Receipt> log;
        const std::vector<Command> commands{
            Order{1, sell, 103, 4}, Order{2, sell, 102, 3}, Order{3, sell, 101, 2},
            Order{4, buy, 103, 10}, Cancel{2}, Order{5, buy, 102, 2}};
        for (const auto& command : commands) {
            const auto seq = s.watermark() + 1;
            log.push_back(s.process(seq, seq, command));
        }
        check(log[3].result == Result{4, accepted,
              {{3, 4, 101, 2}, {2, 4, 102, 3}, {1, 4, 103, 4}}, 1}, "three levels");
        check(log[4].result.outcome == already_filled, "filled maker cancel");
        check(s.status(4)->state() == OrderState::partially_filled, "partial taker");
        check(s.book().snapshot(buy) == Orders{{4, buy, 103, 1}, {5, buy, 102, 2}} &&
              s.book().snapshot(sell).empty(), "golden final book");
        return log;
    };
    check(run() == run(), "execution changed between sessions");
}

void conservation() {
    Session s;
    std::mt19937 rng{42};
    std::vector<Quantity> fills(501), cancelled(501);
    for (OrderId i = 1; i <= 500; ++i) {
        const Order order{i, rng() % 2 ? buy : sell, 95 + Price(rng() % 11),
                          1 + Quantity(rng() % 30)};
        const auto inserted = s.process(s.watermark() + 1, i, order);
        for (const auto& t : inserted.new_trades()) {
            fills.at(t.maker) += t.quantity;
            fills.at(t.taker) += t.quantity;
        }
        const OrderId target = 1 + rng() % i;
        const auto c = s.process(s.watermark() + 1, 500 + i, Cancel{target});
        cancelled.at(target) += c.newly_cancelled();
        const auto retry = s.process(s.watermark() + 1, 500 + i, Cancel{target});
        check(retry.replayed && retry.result == c.result && !retry.newly_cancelled(), "retry");
        std::vector<Quantity> resting(501);
        for (auto side : {buy, sell}) {
            for (const auto& o : s.book().snapshot(side)) resting.at(o.id) += o.quantity;
        }
        for (OrderId j = 1; j <= i; ++j) {
            const auto status = s.status(j).value();
            check(status.filled == fills[j] && status.cancelled == cancelled[j] &&
                  status.original.quantity == fills[j] + cancelled[j] + resting[j],
                  "per-order conservation");
        }
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view name = argv[1];
    try {
        if (name == "lifecycle") lifecycle();
        else if (name == "queue") queue();
        else if (name == "identities") identities();
        else if (name == "limits") limits();
        else if (name == "deterministic") deterministic();
        else if (name == "conservation") conservation();
        else return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
