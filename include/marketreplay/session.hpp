#pragma once

#include "marketreplay/order_book.hpp"

#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <variant>

namespace marketreplay {

using Sequence = std::uint64_t;
using CommandId = std::uint64_t;

struct Cancel {
    OrderId id;
    bool operator==(const Cancel&) const = default;
};

using Command = std::variant<Order, Cancel>;

enum class OrderState { open, partially_filled, filled, cancelled };

struct OrderStatus {
    Order original;
    Quantity filled = 0;
    Quantity cancelled = 0;

    [[nodiscard]] Quantity remaining() const {
        return original.quantity - filled - cancelled;
    }
    [[nodiscard]] OrderState state() const;
    bool operator==(const OrderStatus&) const = default;
};

enum class Outcome {
    accepted, invalid_order, duplicate_order, unknown_order,
    already_filled, already_cancelled, command_conflict
};

// Frozen at execution time, including on a rejected request.
struct Result {
    Sequence sequence;
    Outcome outcome;
    std::vector<Trade> trades{};
    Quantity remaining = 0;
    Quantity cancelled = 0;
    bool operator==(const Result&) const = default;
};

struct Receipt {
    Result result;
    bool replayed;

    // Only first executions can generate new downstream effects.
    [[nodiscard]] std::span<const Trade> new_trades() const & {
        return replayed ? std::span<const Trade>{} : std::span<const Trade>{result.trades};
    }
    std::span<const Trade> new_trades() const && = delete;
    [[nodiscard]] Quantity newly_cancelled() const {
        return replayed ? 0 : result.cancelled;
    }
    bool operator==(const Receipt&) const = default;
};

// A single caller supplies contiguous input positions starting at 1.
class Session {
public:
    static constexpr std::string_view rules_version = "0.2.0";

    [[nodiscard]] Receipt process(Sequence seq, CommandId id, Command command);
    [[nodiscard]] Sequence watermark() const { return watermark_; }
    [[nodiscard]] std::optional<OrderStatus> status(OrderId id) const;
    [[nodiscard]] const OrderBook& book() const { return book_; }

private:
    struct Record {
        Command command;
        Result result;
    };

    [[nodiscard]] Result apply(Sequence seq, Order order);
    [[nodiscard]] Result apply(Sequence seq, Cancel cancel);

    OrderBook book_;
    Sequence watermark_ = 0;
    std::unordered_map<OrderId, OrderStatus> orders_;
    std::unordered_map<CommandId, Record> history_;
};

}  // namespace marketreplay
