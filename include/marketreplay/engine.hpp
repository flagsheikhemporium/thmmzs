#pragma once

#include "marketreplay/session.hpp"

#include <memory>

namespace marketreplay {

// A missing total means the exact level exceeds Quantity. Two overflows
// cannot be treated as evidence that the underlying quantities agree.
struct PriceLevel {
    Price price;
    std::optional<Quantity> quantity;
    bool operator==(const PriceLevel&) const = default;
};

struct Visibility {
    bool receipts;
    bool trades;
    bool queues;
    bool levels;
    bool active_ids;
};

// One writer per engine. Snapshots are owned copies, best price first.
// Reset before reuse after a failed operation or at a new log boundary.
class Engine {
public:
    virtual ~Engine() = default;
    virtual Visibility visibility() const = 0;
    virtual void reset() = 0;
    virtual Receipt apply(Sequence seq, CommandId id, const Command& command) = 0;
    virtual std::vector<Order> snapshot(Side side) const = 0;
    virtual std::vector<PriceLevel> levels(Side side) const = 0;
    virtual std::vector<OrderId> active_ids() const = 0;  // ascending
};

std::unique_ptr<Engine> make_reference();
std::unique_ptr<Engine> make_indexed();

}  // namespace marketreplay
