#include "marketreplay/order_book.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace marketreplay {
namespace {
bool better(Side side, Price price, Price other) {
    return side == Side::buy ? price > other : price < other;
}

bool crosses(const Order& incoming, Price resting_price) {
    return incoming.side == Side::buy ? incoming.price >= resting_price
                                      : incoming.price <= resting_price;
}
}  // namespace

std::optional<std::int64_t> Trade::notional() const {
    if (price <= 0 || quantity <= 0 ||
        price > std::numeric_limits<std::int64_t>::max() / quantity) {
        return std::nullopt;
    }
    return price * quantity;
}

std::vector<Trade> OrderBook::submit(Order incoming) {
    if (!incoming.valid()) {
        throw std::invalid_argument("invalid side, price or quantity");
    }

    std::vector<Trade> trades;
    while (incoming.quantity > 0) {
        auto best = resting_.end();
        for (auto it = resting_.begin(); it != resting_.end(); ++it) {
            if (it->side == incoming.side) {
                continue;
            }
            // Strict improvement preserves the earliest order at equal prices.
            if (best == resting_.end() || better(it->side, it->price, best->price)) {
                best = it;
            }
        }
        if (best == resting_.end() || !crosses(incoming, best->price)) {
            resting_.push_back(incoming);
            break;
        }

        // Allocate before the first mutation. Each maker can fill at most
        // once, and a residual can only rest after a maker has been erased.
        if (trades.empty() && incoming.quantity > best->quantity) {
            trades.reserve(resting_.size());
        }
        const Quantity fill = std::min(incoming.quantity, best->quantity);
        // Execute at the resting price. A partially filled maker stays in
        // place so it keeps priority over later orders at that price.
        trades.push_back({best->id, incoming.id, best->price, fill});
        incoming.quantity -= fill;
        best->quantity -= fill;
        if (best->quantity == 0) {
            resting_.erase(best);
        }
    }
    return trades;
}

Quantity OrderBook::cancel(OrderId id) {
    const auto it = std::find_if(resting_.begin(), resting_.end(),
                                 [id](const Order& order) { return order.id == id; });
    if (it == resting_.end()) return 0;
    const Quantity cancelled = it->quantity;
    resting_.erase(it);
    return cancelled;
}

std::optional<Quantity> OrderBook::total_quantity(Side side) const {
    Quantity total = 0;
    for (const auto& order : resting_) {
        if (order.side != side) continue;
        if (order.quantity > std::numeric_limits<Quantity>::max() - total) return std::nullopt;
        total += order.quantity;
    }
    return total;
}

std::vector<Order> OrderBook::snapshot(Side side) const {
    std::vector<Order> orders;
    for (const auto& order : resting_) {
        if (order.side == side) {
            orders.push_back(order);
        }
    }
    // Filtering preserves arrival order. A stable sort keeps that FIFO
    // order within each price level in the replay's final book.
    std::stable_sort(orders.begin(), orders.end(), [side](const Order& a, const Order& b) {
        return better(side, a.price, b.price);
    });
    return orders;
}
}  // namespace marketreplay
