// 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
// Opt-in historical witness. Compile against each pinned upstream header tree.
#include <cstdint>
#include <iostream>
#include <book/order_book.h>

namespace lb = liquibook::book;
struct Limit {
    bool buy;
    lb::Quantity lots;
    bool is_buy() const { return buy; }
    lb::Price price() const { return 100; }
    lb::Price stop_price() const { return 0; }
    lb::Quantity order_qty() const { return lots; }
};

using Handle = const Limit*;
struct Witness : lb::OrderBook<Handle> {
    lb::Quantity filled = 0, before = 0, after = 0;
    int callbacks = 0;
    void on_fill(const Handle&, const Handle&, lb::Quantity qty, lb::Price, bool, bool) override {
        filled += qty;
    }
    void on_replace(const Handle&, lb::Quantity current, lb::Quantity next, lb::Price) override {
        ++callbacks;
        before = current;
        after = next;
    }
};

int main() {
    // Bits select post, partial fill and replace. Run each subset from empty.
    for (unsigned mask = 0; mask < 8; ++mask) {
        Limit maker{false, 10}, taker{true, 4};
        Witness book;
        if (mask & 1) book.add(&maker);
        if (mask & 2) book.add(&taker);
        if (mask & 4) book.replace(&maker, -2);
        std::cout << mask << ' ' << book.filled << ' ' << book.callbacks << ' ' << book.before
                  << ' ' << book.after << '\n';
    }
}
