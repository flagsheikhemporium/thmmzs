// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "marketreplay/engine.hpp"

#include <algorithm>
#include <limits>

namespace marketreplay {
namespace {
class Reference final : public Engine {
    Session session_;

public:
    Visibility visibility() const override { return {true, true, true, true, true}; }
    void reset() override { session_ = Session{}; }

    Receipt apply(Sequence seq, CommandId id, const Command& command) override {
        return session_.process(seq, id, command);
    }

    std::vector<Order> snapshot(Side side) const override {
        return session_.book().snapshot(side);
    }

    // Derive both views from the resting orders. This gives us an independent
    // check on the candidate's incrementally maintained totals and ID index.
    std::vector<PriceLevel> levels(Side side) const override {
        std::vector<PriceLevel> result;
        for (const auto& order : snapshot(side)) {
            if (result.empty() || result.back().price != order.price)
                result.push_back({order.price, 0});
            auto& total = result.back().quantity;
            if (total && *total <= std::numeric_limits<Quantity>::max() - order.quantity)
                *total += order.quantity;
            else
                total.reset();
        }
        return result;
    }

    std::vector<OrderId> active_ids() const override {
        std::vector<OrderId> result;
        for (auto side : {Side::buy, Side::sell})
            for (const auto& order : snapshot(side)) result.push_back(order.id);
        std::sort(result.begin(), result.end());
        return result;
    }
};
}  // namespace

std::unique_ptr<Engine> make_reference() { return std::make_unique<Reference>(); }
}  // namespace marketreplay
