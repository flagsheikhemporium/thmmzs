#pragma once

#include "marketreplay/engine.hpp"

namespace marketreplay {

struct Execution {
    Command command;
    Result result;
    bool operator==(const Execution&) const = default;
};

// Only values cross a process boundary. Map nodes, iterators and cached
// totals belong to the running engine and are rebuilt from the FIFO rows.
struct Checkpoint {
    Sequence last = 0;
    std::vector<Order> bids, asks;
    std::unordered_map<OrderId, Outcome> closed;
    std::unordered_map<CommandId, Execution> history;
    bool operator==(const Checkpoint&) const = default;
};

class CheckpointEngine : public Engine {
public:
    virtual Checkpoint checkpoint() const = 0;
    virtual void restore(const Checkpoint& state) = 0;
};

std::unique_ptr<CheckpointEngine> make_recoverable();

}  // namespace marketreplay
