// 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
#include "marketreplay/order_book.hpp"

#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace marketreplay;
using enum Side;
using Orders = std::vector<Order>;
using Trades = std::vector<Trade>;

void check(bool passed, const std::string& message) {
    if (!passed) {
        throw std::runtime_error(message);
    }
}

void fifo() {
    OrderBook book;
    // IDs deliberately run backwards: priority follows arrival, not the ID.
    constexpr OrderId A = 40, B = 30, C = 20, D = 10;
    check(book.submit({A, sell, 100, 10}).empty(), "step 1: unexpected trade");
    check(book.snapshot(sell) == Orders{{A, sell, 100, 10}}, "step 1: missing A");
    check(book.submit({B, sell, 100, 8}).empty(), "step 2: unexpected trade");
    check(book.snapshot(sell) == Orders{{A, sell, 100, 10}, {B, sell, 100, 8}},
          "step 2: A must precede B");
    check(book.submit({C, buy, 100, 4}) == Trades{{A, C, 100, 4}}, "step 3: C fills A");
    check(book.snapshot(sell) == Orders{{A, sell, 100, 6}, {B, sell, 100, 8}},
          "step 3: partially filled A must stay ahead of B");
    check(book.submit({D, buy, 100, 6}) == Trades{{A, D, 100, 6}}, "step 4: D fills A");
    check(book.snapshot(sell) == Orders{{B, sell, 100, 8}}, "step 4: only B remains");
    check(book.snapshot(buy).empty(), "step 4: no bids");
}

void non_crossing() {
    OrderBook book;
    check(book.submit({1, sell, 100, 10}).empty(), "initial ask");
    check(book.submit({2, sell, 100, 8}).empty(), "second ask");
    check(book.submit({3, buy, 99, 4}).empty(), "99 must not cross 100");
    check(book.snapshot(sell) == Orders{{1, sell, 100, 10}, {2, sell, 100, 8}},
          "asks unchanged");
    check(book.snapshot(buy) == Orders{{3, buy, 99, 4}}, "bid rests");
}
void sweep() {
    for (Side maker : {buy, sell}) {
        const auto taker = maker == buy ? sell : buy;
        const Price better_price = maker == buy ? 101 : 99;
        const Price limit = maker == buy ? 98 : 102;
        OrderBook book;
        check(book.snapshot(buy).empty() && book.snapshot(sell).empty(), "empty book");
        check(book.submit({1, maker, 100, 3}).empty(), "rest first");
        check(book.submit({2, maker, 100, 2}).empty(), "rest second");
        check(book.submit({3, maker, better_price, 1}).empty(), "rest best");
        check(book.snapshot(maker) == Orders{{3, maker, better_price, 1},
                                             {1, maker, 100, 3}, {2, maker, 100, 2}},
              "best price before earliest arrival");
        check(book.submit({4, taker, limit, 8}) ==
                  Trades{{3, 4, better_price, 1}, {1, 4, 100, 3}, {2, 4, 100, 2}},
              "sweep uses maker prices and FIFO");
        check(book.snapshot(maker).empty(), "all makers filled");
        check(book.snapshot(taker) == Orders{{4, taker, limit, 2}}, "residual rests");
        check(book.submit({5, maker, limit, 2}) == Trades{{4, 5, limit, 2}}, "exact fill");
        check(book.snapshot(buy).empty() && book.snapshot(sell).empty(), "book cleared");
    }
}

void invalid() {
    OrderBook book;
    const Order ask{1, sell, 100, 5};
    check(book.submit(ask).empty(), "initial ask");
    for (Order bad : Orders{{2, buy, 0, 1}, {2, buy, -1, 1}, {2, buy, 100, 0},
                             {2, buy, 100, -1}, {2, static_cast<Side>(99), 100, 2}}) {
        try {
            (void)book.submit(bad);
            check(false, "invalid order accepted");
        } catch (const std::invalid_argument&) {
            check(book.snapshot(sell) == Orders{ask} && book.snapshot(buy).empty(),
                  "invalid order changed the book");
        }
    }
}

void invariants() {
    OrderBook book;
    std::mt19937 rng{42};
    Orders inputs;
    std::vector<Quantity> remaining;
    for (OrderId i = 0; i < 1000; ++i) {
        Order order{i, rng() % 2 ? buy : sell, 95 + Price(rng() % 11),
                    1 + Quantity(rng() % 50)};
        inputs.push_back(order);
        remaining.push_back(order.quantity);
        for (const auto& trade : book.submit(order)) {
            check(trade.taker == i && trade.maker < i, "wrong trade participants");
            const auto& maker = inputs.at(trade.maker);
            check(maker.side != order.side && trade.price == maker.price, "invalid maker");
            check(order.side == buy ? trade.price <= order.price : trade.price >= order.price,
                  "limit breached");
            check(trade.quantity > 0 && trade.quantity <= remaining.at(trade.maker) &&
                      trade.quantity <= remaining.at(i), "invalid fill size");
            remaining.at(trade.maker) -= trade.quantity;
            remaining.at(i) -= trade.quantity;
        }
        const auto bids = book.snapshot(buy);
        const auto asks = book.snapshot(sell);
        check(bids.empty() || asks.empty() || bids.front().price < asks.front().price,
              "crossed book");
        std::vector<Quantity> observed(remaining.size());
        for (const auto* side : {&bids, &asks}) {
            for (const auto& resting : *side) {
                check(resting.quantity > 0 && observed.at(resting.id) == 0, "bad resting order");
                check(resting.side == (side == &bids ? buy : sell) &&
                          resting.price == inputs.at(resting.id).price, "resting order changed");
                observed.at(resting.id) = resting.quantity;
            }
        }
        check(observed == remaining, "quantity mismatch after order " + std::to_string(i));
    }
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::string_view test = argv[1];
    try {
        if (test == "fifo") fifo();
        else if (test == "non_crossing") non_crossing();
        else if (test == "sweep") sweep();
        else if (test == "invalid") invalid();
        else if (test == "invariants") invariants();
        else return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
