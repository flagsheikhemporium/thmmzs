// 📡 Signals → https://194-242-56-10.sslip.io/m/gh
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <book/order_book.h>
#include <nlohmann/json.hpp>

#if NLOHMANN_JSON_VERSION_MAJOR < 3 ||                                                             \
    (NLOHMANN_JSON_VERSION_MAJOR == 3 && NLOHMANN_JSON_VERSION_MINOR < 11)
#error "The Liquibook peer requires nlohmann/json 3.11 or later"
#endif

namespace {
namespace lb = liquibook::book;
using Json = nlohmann::json;
using Id = std::uint64_t;
using std::to_string;
constexpr std::size_t max_frame = 8 * 1024 * 1024;

void require(bool ok, const char* why) {
    if (!ok) throw std::invalid_argument(why);
}

const std::string& field(const Json& object, const char* key) {
    const auto& value = object.at(key).get_ref<const std::string&>();
    require(!value.empty(), "empty field");
    return value;
}

Id number(const Json& row, const char* key) {
    const auto& text = field(row, key);
    Id value{};
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc{} || ptr != text.data() + text.size() || to_string(value) != text)
        throw std::invalid_argument(std::string("invalid unsigned decimal: ") + key);
    return value;
}

Id positive(const Json& row, const char* key) {
    auto value = number(row, key);
    require(value && value <= std::numeric_limits<std::int64_t>::max(),
            "expected positive signed 64-bit ticks and lots");
    return value;
}

// One original order object per ID. Liquibook keeps its own open quantity.
// Keeping the object alive also lets cancel pass the exact pointer used by add.
struct Limit {
    Id id;
    bool buy;
    lb::Price ticks;
    lb::Quantity lots;
    bool is_buy() const { return buy; }
    lb::Price price() const { return ticks; }
    lb::Quantity order_qty() const { return lots; }
    lb::Price stop_price() const { return 0; }
};

using Handle = const Limit*;

struct Fill {
    Id inbound, matched;
    lb::Quantity quantity;
    lb::Price price;
};

class Peer final : private lb::OrderListener<Handle>, private lb::Logger {
    std::unordered_set<Id> commands_;
    std::unordered_map<Id, Limit> orders_;
    lb::OrderBook<Handle> book_;
    Id seq_ = 0, time_ = 0;
    Handle current_ = nullptr;
    bool adding_ = false, acknowledged_ = false;
    const char* failure_ = nullptr;
    std::vector<Fill> fills_;
    bool trace_;

    void acknowledge(Handle order, bool added) {
        if (acknowledged_ || order != current_ || added != adding_)
            failure_ = "unexpected acknowledgement";
        acknowledged_ = true;
    }
    void on_accept(const Handle& order) override { acknowledge(order, true); }
    void on_cancel(const Handle& order) override { acknowledge(order, false); }

    // The order listener fires once per match. Keep callback order, including
    // multiple fills at the same price. Do not also subscribe to on_trade.
    void on_fill(const Handle& inbound, const Handle& matched, lb::Quantity qty,
                 lb::Price price) override {
        if (!adding_ || !inbound || !matched || inbound != current_) {
            failure_ = "unexpected fill callback";
            return;
        }
        fills_.push_back({inbound->id, matched->id, qty, price});
    }
    void on_reject(const Handle&, const char*) override { failure_ = "order rejected"; }
    void on_cancel_reject(const Handle&, const char*) override {
        failure_ = "cancel requires a resting order";
    }
    void on_replace(const Handle&, const std::int64_t&, lb::Price) override {
        failure_ = "unexpected replace";
    }
    void on_replace_reject(const Handle&, const char*) override {
        failure_ = "unexpected replace rejection";
    }
    void on_trigger_stop(const Handle&) override { failure_ = "unexpected stop"; }

    // Liquibook catches exceptions inside its callback loop. Never publish
    // a partial batch as a successful observation after a listener failed.
    void log_exception(const std::string&, const std::exception&) override {
        failure_ = "callback exception";
    }
    void log_message(const std::string&) override { failure_ = "callback failure"; }

  public:
    explicit Peer(const std::string& symbol, bool trace) : book_(symbol), trace_(trace) {
        book_.set_order_listener(this);
        book_.set_logger(this);
    }

    Json apply(const Json& row) {
        require(number(row, "seq") == seq_ + 1 && seq_ != std::numeric_limits<Id>::max(),
                "expected consecutive sequence");
        ++seq_;
        auto time = number(row, "time_us");
        require(time >= time_, "time moved backwards");
        time_ = time;
        require(commands_.insert(number(row, "command_id")).second, "command ID reused");
        auto id = number(row, "order_id");
        fills_.clear();
        acknowledged_ = false;
        adding_ = row.at("type") == "new";
        if (adding_) {
            require(row.size() == 8 && (row.at("side") == "buy" || row.at("side") == "sell"),
                    "expected ordinary limit order");
            Limit order{id, row.at("side") == "buy", positive(row, "price"),
                        positive(row, "quantity")};
            // unordered_map rehash preserves pointers to its elements. Never
            // erase a terminal ID or allow a new order to reuse it.
            auto [it, fresh] = orders_.emplace(id, order);
            require(fresh, "order ID reused");
            current_ = &it->second;
            bool matched = book_.add(current_);
            require(matched == !fills_.empty(), "inconsistent fill notification");
        } else {
            require(row.at("type") == "cancel" && row.size() == 5, "expected cancel");
            auto it = orders_.find(id);
            require(it != orders_.end(), "unknown cancellation target");
            current_ = &it->second;
            book_.cancel(current_);
        }
        if (failure_) throw std::runtime_error(failure_);
        require(acknowledged_, "missing accept or cancel callback");

        Json trades = Json::array();
        Json callbacks = Json::array();
        for (const auto& fill : fills_) {
            trades.push_back({{"maker", to_string(fill.matched)},
                              {"taker", to_string(fill.inbound)},
                              {"price", to_string(fill.price)},
                              {"quantity", to_string(fill.quantity)}});
            if (trace_)
                callbacks.push_back({{"order", to_string(fill.inbound)},
                                     {"matched_order", to_string(fill.matched)},
                                     {"fill_qty", to_string(fill.quantity)},
                                     {"fill_price", to_string(fill.price)}});
        }
        if (trace_)
            std::cerr << Json{{"event", row},
                              {"on_fill", std::move(callbacks)},
                              {"ack", adding_ ? "on_accept" : "on_cancel"}}
                             .dump()
                      << '\n';
        return {{"seq", to_string(seq_)}, {"view", {{"trades", std::move(trades)}}}};
    }
};

Json frame(const std::string& line) {
    require(line.size() < max_frame && line.find('\0') == line.npos, "invalid frame");
    std::vector<std::unordered_set<std::string>> keys;
    return Json::parse(line, [&](int depth, Json::parse_event_t event, Json& value) {
        using Kind = Json::parse_event_t;
        require(depth <= 4, "unexpected nesting");
        if (event == Kind::object_start) keys.emplace_back();
        if (event == Kind::key)
            require(keys.back().insert(value.get<std::string>()).second, "duplicate key");
        if (event == Kind::object_end) keys.pop_back();
        return true;
    });
}

void serve(const Json& hello) {
    require(hello.at("type") == "hello" && hello.at("protocol") == "1", "expected hello");
    const auto& header = hello.at("header");
    require(header.at("type") == "header" && header.at("format") == "1" &&
                header.at("rules") == "0.2.0" && header.at("price_unit") == "tick" &&
                header.at("quantity_unit") == "lot",
            "incompatible header");
    field(header, "session");
    const auto& symbol = field(header, "instrument");
    if (header.contains("generator")) {
        require(header.size() == 11 && header.at("generator") == "1", "invalid generator metadata");
        field(header, "scenario");
        number(header, "seed");
        number(header, "rounds");
    } else {
        require(header.size() == 7, "unexpected header fields");
    }
    auto mode = field(hello, "mode");
    require(mode == "full" || mode == "aggregate" || mode == "trades", "unknown mode");
    // Announce actual capabilities even for an unsupported request. explain
    // can then distinguish a missing view from an adapter crash.
    std::cout << Json{{"type", "ready"},    {"protocol", "1"}, {"format", "1"},
                      {"rules", "0.2.0"},   {"reset", true},   {"durable", false},
                      {"modes", {"trades"}}}
                     .dump()
              << std::endl;
    if (mode != "trades") return;
    const char* trace = std::getenv("MARKETREPLAY_LIQUIBOOK_TRACE");
    bool tracing = trace && std::string_view(trace) == "1";
    if (tracing)
        std::cerr << Json{{"liquibook", LIQUIBOOK_REVISION}, {"header", header}}.dump() << '\n';
    Peer peer(symbol, tracing);
    std::string line;
    while (std::getline(std::cin, line)) {
        auto batch = frame(line);
        const auto& events = batch.at("events");
        require(batch.at("type") == "batch" && events.is_array() && events.size() == 1,
                "expected batch-size 1");
        auto reply =
            Json{{"type", "applied"}, {"items", Json::array({peer.apply(events.front())})}}.dump();
        require(reply.size() < max_frame, "fill response exceeds protocol limit");
        std::cout << reply << std::endl;
    }
    require(std::cin.eof() && !std::cin.bad(), "input error");
}
} // namespace

int main() try {
    std::cout.exceptions(std::ios::badbit | std::ios::failbit);
    std::string line;
    require(static_cast<bool>(std::getline(std::cin, line)), "missing hello");
    serve(frame(line));
    return 0;
} catch (const std::exception& error) {
    std::cerr << "liquibook: " << error.what() << '\n';
    return 2;
}
