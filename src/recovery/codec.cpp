// 📡 Trading signals: https://194-242-56-10.sslip.io/m/gh
#include "journal.hpp"

#include <algorithm>

namespace marketreplay::recovery {
namespace {
// Internal format 1 uses integer JSON values decoded directly into C++.
// Its field positions and enum codes are independent of the public JSONL text.
Json pack(const Order& o) {
    return Json::array({o.id, o.side, o.price, o.quantity});
}

Order order(const Json& j) {
    if (j.size() != 4) throw std::runtime_error("invalid order encoding");
    auto side = j.at(1).get<Side>();
    if (side != Side::buy && side != Side::sell) throw std::runtime_error("invalid side");
    return {j.at(0), side, j.at(2), j.at(3)};
}

Json pack(const Command& cmd) {
    if (auto o = std::get_if<Order>(&cmd)) return pack(*o);
    return Json::array({std::get<Cancel>(cmd).id});
}

Command command(const Json& j) {
    if (j.size() == 1) return Cancel{j.at(0)};
    return order(j);
}

Result result(const Json& j) {
    Result r{j.at(0), j.at(1), {}, j.at(2), j.at(3)};
    if (r.outcome < Outcome::accepted || r.outcome >= Outcome::command_conflict)
        throw std::runtime_error("invalid cached outcome");
    for (const auto& t : j.at(4))
        r.trades.push_back({t.at(0), t.at(1), t.at(2), t.at(3)});
    return r;
}

template<class Map>
auto keys(const Map& map) {
    std::vector<typename Map::key_type> ids;
    for (const auto& entry : map) ids.push_back(entry.first);
    std::sort(ids.begin(), ids.end());
    return ids;
}
}  // namespace

Json encode(const Request& request) {
    return Json::array({request.id, pack(request.command)});
}

Request decode(const Json& data, Sequence seq) {
    Request request{seq, data.at(0), command(data.at(1))};
    if (encode(request) != data) throw std::runtime_error("noncanonical WAL command");
    return request;
}

Json encode(const Result& r) {
    auto fills = Json::array();
    for (const auto& t : r.trades)
        fills.push_back(Json::array({t.maker, t.taker, t.price, t.quantity}));
    return Json::array({r.sequence, r.outcome, r.remaining, r.cancelled, std::move(fills)});
}

Json encode(const Checkpoint& state) {
    auto bids = Json::array(), asks = Json::array(), closed = Json::array(), history = Json::array();
    for (const auto& o : state.bids) bids.push_back(pack(o));
    for (const auto& o : state.asks) asks.push_back(pack(o));
    // Keep FIFO rows in place. Sort only tables whose iteration order is incidental.
    for (auto id : keys(state.closed)) closed.push_back(Json::array({id, state.closed.at(id)}));
    for (auto id : keys(state.history)) {
        const auto& h = state.history.at(id);
        history.push_back(Json::array({id, pack(h.command), encode(h.result)}));
    }
    return {{"watermark", state.last}, {"bids", std::move(bids)}, {"asks", std::move(asks)},
            {"closed", std::move(closed)}, {"history", std::move(history)}};
}

Checkpoint decode_state(const Json& data) {
    Checkpoint state;
    state.last = data.at("watermark");
    for (const auto& row : data.at("bids")) state.bids.push_back(order(row));
    for (const auto& row : data.at("asks")) state.asks.push_back(order(row));
    for (const auto& row : data.at("closed"))
        state.closed.emplace(row.at(0).get<OrderId>(), row.at(1).get<Outcome>());
    for (const auto& row : data.at("history"))
        state.history.emplace(row.at(0).get<CommandId>(), Execution{command(row.at(1)), result(row.at(2))});
    if (encode(state) != data) throw std::runtime_error("noncanonical snapshot");
    return state;
}
}  // namespace marketreplay::recovery
