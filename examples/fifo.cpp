#include "marketreplay/order_book.hpp"

#include <iostream>

int main() {
    using namespace marketreplay;
    OrderBook book;
    const Order commands[] = {
        {'A', Side::sell, 100, 10},
        {'B', Side::sell, 100, 8},
        {'C', Side::buy, 100, 4},
        {'D', Side::buy, 100, 6},
    };
    for (const auto& order : commands) {
        std::cout << char(order.id) << "  ";
        for (const auto& trade : book.submit(order)) {
            std::cout << "filled " << trade.quantity << " with " << char(trade.maker)
                      << " at " << trade.price << "  ";
        }
        std::cout << "asks:";
        for (const auto& ask : book.snapshot(Side::sell)) {
            std::cout << ' ' << char(ask.id) << '(' << ask.quantity << ')';
        }
        std::cout << '\n';
    }
}
