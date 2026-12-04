// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "marketreplay/checkpoint.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <stdexcept>

namespace marketreplay {
namespace {
using Queue = std::list<Order>;

struct Level {
    Queue fifo;
    std::optional<Quantity> total = 0;

    void add(Quantity lots) {
        if (!total) return;
        if (lots > std::numeric_limits<Quantity>::max() - *total) total.reset();
        else *total += lots;
    }

    // Call after changing the queue. Only an overflowing level needs a
    // rescan to find out when its aggregate becomes representable again.
    void subtract(Quantity lots) {
        if (total) {
            *total -= lots;
        } else {
            total = 0;
            for (const auto& order : fifo) add(order.quantity);
        }
    }
};

struct Priority {
    Side side;
    bool operator()(Price a, Price b) const {
        return side == Side::buy ? a > b : a < b;
    }
};
using Ladder = std::map<Price, Level, Priority>;

#ifdef MARKETREPLAY_CACHE_LEVEL
struct Location {
    Ladder::iterator level;
    Queue::iterator order;
};
#else
using Location = Queue::iterator;
#endif

class Indexed final : public CheckpointEngine {
    Ladder bids_{Priority{Side::buy}};
    Ladder asks_{Priority{Side::sell}};
    // Cached iterators survive unrelated erases and hash rehashes. Retire an
    // ID before removing its node, and erase a level only once it is empty.
    std::unordered_map<OrderId, Location> live_;
    std::unordered_map<OrderId, Outcome> closed_;
    std::unordered_map<CommandId, Execution> history_;
    Sequence last_ = 0;
#ifdef MARKETREPLAY_TEST_FAULTS
    std::string_view fault_;
#endif

    Ladder& ladder(Side side) { return side == Side::buy ? bids_ : asks_; }

    void retire(OrderId id, Outcome reason) {
        closed_.emplace(id, reason);
#ifdef MARKETREPLAY_TEST_FAULTS
        // Leave a stale key, never a dangling iterator. Closed IDs are
        // checked before looking up an active order on any later command.
        if (fault_ == "index") {
            live_.at(id) = Location{};
            return;
        }
#endif
        live_.erase(id);
    }

    void cancel(Cancel request, Result& result) {
        if (auto done = closed_.find(request.id); done != closed_.end()) {
            result.outcome = done->second;
            return;
        }
        auto found = live_.find(request.id);
        if (found == live_.end()) {
            result.outcome = Outcome::unknown_order;
            return;
        }
        // Copy the location before retire() invalidates the hash entry.
#ifdef MARKETREPLAY_CACHE_LEVEL
        auto [level, node] = found->second;
        auto& side = ladder(node->side);
#else
        auto node = found->second;
        auto& side = ladder(node->side);
        auto level = side.find(node->price);
#endif
        result.cancelled = node->quantity;
        retire(request.id, Outcome::already_cancelled);
        level->second.fifo.erase(node);
        level->second.subtract(result.cancelled);
        if (level->second.fifo.empty()) side.erase(level);
    }

    void submit(Order order, Result& result) {
        if (order.price <= 0 || order.quantity <= 0 ||
            (order.side != Side::buy && order.side != Side::sell)) {
            result.outcome = Outcome::invalid_order;
            return;
        }
        if (closed_.contains(order.id) || live_.contains(order.id)) {
            result.outcome = Outcome::duplicate_order;
            return;
        }

        // begin() is always the best opposite price. Exhaust that level's
        // FIFO before crossing the next price, without sorting by order ID.
        auto& opposite = order.side == Side::buy ? asks_ : bids_;
        while (order.quantity && !opposite.empty()) {
            auto best = opposite.begin();
            if (order.side == Side::buy ? best->first > order.price : best->first < order.price)
                break;
            auto& level = best->second;
            auto& maker = level.fifo.front();
            const Quantity lots = std::min(maker.quantity, order.quantity);
            result.trades.push_back({maker.id, order.id, maker.price, lots});
            order.quantity -= lots;
            maker.quantity -= lots;
#ifdef MARKETREPLAY_TEST_FAULTS
            if (fault_ == "price") result.trades.back().price = order.price;
            if (fault_ == "fifo" && maker.quantity)
                level.fifo.splice(level.fifo.end(), level.fifo, level.fifo.begin());
#endif
            if (!maker.quantity) {
                retire(maker.id, Outcome::already_filled);
                level.fifo.pop_front();
            }
            level.subtract(lots);
            if (level.fifo.empty()) opposite.erase(best);
        }

        result.remaining = order.quantity;
        if (order.quantity) rest(order);
        else closed_.emplace(order.id, Outcome::already_filled);
    }

    // Restoring an existing queue must never run the matching loop.
    void rest(Order order) {
#ifdef MARKETREPLAY_CACHE_LEVEL
        // Spend one extra iterator per live ID to skip the cancellation
        // lookup. Workloads with few levels may never recover this cost.
        auto level = ladder(order.side).try_emplace(order.price).first;
        auto& fifo = level->second.fifo;
        fifo.push_back(order);
        level->second.add(order.quantity);
        live_.emplace(order.id, Location{level, std::prev(fifo.end())});
#else
        auto& level = ladder(order.side)[order.price];
        level.fifo.push_back(order);
        level.add(order.quantity);
        live_.emplace(order.id, std::prev(level.fifo.end()));
#endif
    }

public:
#ifdef MARKETREPLAY_TEST_FAULTS
    explicit Indexed(std::string_view fault) : fault_(fault) {}
#endif
    Visibility visibility() const override { return {true, true, true, true, true}; }

    Checkpoint checkpoint() const override {
        return {last_, snapshot(Side::buy), snapshot(Side::sell), closed_, history_};
    }

    void restore(const Checkpoint& state) override {
        reset();
        closed_ = state.closed;
        history_ = state.history;
        for (const auto& [id, reason] : closed_) {
            if (reason != Outcome::already_cancelled && reason != Outcome::already_filled)
                throw std::invalid_argument("invalid closed order state");
        }
        for (const auto& [id, record] : history_) {
            if (!record.result.sequence || record.result.sequence > state.last)
                throw std::invalid_argument("invalid cached sequence");
        }
        for (auto side : {Side::buy, Side::sell}) {
            const auto& rows = side == Side::buy ? state.bids : state.asks;
            for (auto order : rows) {
                if (!order.valid() || order.side != side || closed_.contains(order.id) ||
                    live_.contains(order.id))
                    throw std::invalid_argument("invalid resting order");
                rest(order);
            }
            if (snapshot(side) != rows) throw std::invalid_argument("unordered checkpoint");
        }
        if (!bids_.empty() && !asks_.empty() && bids_.begin()->first >= asks_.begin()->first)
            throw std::invalid_argument("crossed checkpoint");
        last_ = state.last;
    }

    void reset() override {
        live_.clear();
        bids_.clear();
        asks_.clear();
        closed_.clear();
        history_.clear();
        last_ = 0;
    }

    Receipt apply(Sequence seq, CommandId id, const Command& command) override {
        if (last_ == std::numeric_limits<Sequence>::max() || seq != last_ + 1)
            throw std::invalid_argument("expected consecutive input sequence");

        // The input position advances on every delivery. Only the first
        // delivery of a command ID may change queues or publish trades.
        if (auto prior = history_.find(id); prior != history_.end()) {
            last_ = seq;
            if (prior->second.command == command) return {prior->second.result, true};
            return {{seq, Outcome::command_conflict}, false};
        }
        Result result{seq, Outcome::accepted};
        if (auto order = std::get_if<Order>(&command)) submit(*order, result);
        else cancel(std::get<Cancel>(command), result);
        history_.emplace(id, Execution{command, result});
        last_ = seq;
        return {std::move(result), false};
    }

    std::vector<Order> snapshot(Side side) const override {
        std::vector<Order> orders;
        for (const auto& entry : (side == Side::buy ? bids_ : asks_)) {
            const auto& fifo = entry.second.fifo;
            orders.insert(orders.end(), fifo.begin(), fifo.end());
        }
        return orders;
    }

    std::vector<PriceLevel> levels(Side side) const override {
        std::vector<PriceLevel> result;
        for (const auto& [price, level] : (side == Side::buy ? bids_ : asks_))
            result.push_back({price, level.total});
        return result;
    }

    std::vector<OrderId> active_ids() const override {
        std::vector<OrderId> ids;
        for (const auto& entry : live_) ids.push_back(entry.first);
        std::sort(ids.begin(), ids.end());
        return ids;
    }
};
}  // namespace

#ifdef MARKETREPLAY_TEST_FAULTS
std::unique_ptr<Engine> make_faulty(std::string_view fault) {
    return std::make_unique<Indexed>(fault);
}
#else
std::unique_ptr<CheckpointEngine> make_recoverable() { return std::make_unique<Indexed>(); }
std::unique_ptr<Engine> make_indexed() { return make_recoverable(); }
#endif
}  // namespace marketreplay
