#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace marketreplay {

using OrderId = std::uint64_t;
using Price = std::int64_t;     // ticks
using Quantity = std::int64_t;  // lots

enum class Side { buy, sell };

struct Order {
    OrderId id;
    Side side;
    Price price;
    Quantity quantity;

    [[nodiscard]] bool valid() const {
        return price > 0 && quantity > 0 && (side == Side::buy || side == Side::sell);
    }
    bool operator==(const Order&) const = default;
};

struct Trade {
    OrderId maker;
    OrderId taker;
    Price price;
    Quantity quantity;

    // tick-lots, or nullopt when the product cannot be represented.
    [[nodiscard]] std::optional<std::int64_t> notional() const;
    bool operator==(const Trade&) const = default;
};

// Single instrument. The caller supplies a fresh order ID for each submission.
class OrderBook {
public:
    [[nodiscard]] std::vector<Trade> submit(Order incoming);
    [[nodiscard]] Quantity cancel(OrderId id);  // zero if absent
    [[nodiscard]] std::optional<Quantity> total_quantity(Side side) const;

    // Best price first, then arrival order. Quantities are remaining lots.
    [[nodiscard]] std::vector<Order> snapshot(Side side) const;

private:
    std::vector<Order> resting_;
};

}  // namespace marketreplay
