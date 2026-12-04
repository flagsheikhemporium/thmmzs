// 📡 Signals → https://194-242-56-10.sslip.io/m/gh
#include "log.hpp"
#include "reader.hpp"

#include <chrono>
#include <iomanip>
#include <iostream>
#include <random>
#include <set>
#include <thread>
#include <utility>

namespace marketreplay::cli {
namespace {
using std::to_string;

Json parse(const std::string& line) {
    if (line.find('\0') != std::string::npos)
        throw std::invalid_argument("unexpected NUL byte");
    std::set<std::string> keys;
    // Check keys during parsing, before a repeated key overwrites its first value.
    using Event = Json::parse_event_t;
    auto check = [&](int depth, Event event, Json& item) {
        if (event == Event::array_start || (depth && event == Event::object_start))
            throw std::invalid_argument("expected a flat object");
        if (event == Event::key && !keys.insert(item.get<std::string>()).second)
            throw std::invalid_argument("duplicate field " + item.get<std::string>());
        return true;
    };
    auto row = Json::parse(line, check);
    if (!row.is_object()) throw std::invalid_argument("expected an object");
    for (auto& [key, value] : row.items())
        if (!value.is_string() || value.get_ref<const std::string&>().empty())
            throw std::invalid_argument(key + ": expected a nonempty string");
    return row;
}

const std::string& field(const Json& row, const char* key) {
    if (!row.contains(key)) throw std::invalid_argument(std::string("missing ") + key);
    return row.at(key).get_ref<const std::string&>();
}

template<class T>
T number(const Json& row, const char* key) {
    return decimal<T>(field(row, key), key);
}

void require(const Json& row, const char* key, std::string_view expected) {
    if (field(row, key) != expected)
        throw std::invalid_argument(std::string("unsupported ") + key + ": " + field(row, key));
}

void check_header(const Json& row) {
    require(row, "type", "header");
    require(row, "format", "1");
    require(row, "rules", Session::rules_version);
    require(row, "price_unit", "tick");
    require(row, "quantity_unit", "lot");
    field(row, "session");
    field(row, "instrument");
    // Generator metadata describes the source. Replay always consumes the
    // recorded commands, even if the generator changes in a later release.
    if (row.contains("generator")) {
        require(row, "generator", "1");
        field(row, "scenario");
        number<std::uint64_t>(row, "seed");
        number<std::uint64_t>(row, "rounds");
    }
    if (row.size() != (row.contains("generator") ? 11u : 7u))
        throw std::invalid_argument("unexpected header field");
}

Command command(const Json& row) {
    auto id = number<OrderId>(row, "order_id");
    if (field(row, "type") == "cancel") {
        if (row.size() != 5) throw std::invalid_argument("unexpected cancel field");
        return Cancel{id};
    }
    require(row, "type", "new");
    const auto& side = field(row, "side");
    if (side != "buy" && side != "sell") throw std::invalid_argument("invalid side");
    // Nonpositive prices and quantities are valid log entries. Let the session
    // issue an invalid_order receipt so the rejection can also be replayed.
    auto price = number<Price>(row, "price");
    auto quantity = number<Quantity>(row, "quantity");
    if (row.size() != 8) throw std::invalid_argument("unexpected new order field");
    return Order{id, side == "buy" ? Side::buy : Side::sell, price, quantity};
}

const char* name(Outcome value) {
    switch (value) {
    case Outcome::accepted: return "accepted";
    case Outcome::invalid_order: return "invalid_order";
    case Outcome::duplicate_order: return "duplicate_order";
    case Outcome::unknown_order: return "unknown_order";
    case Outcome::already_filled: return "already_filled";
    case Outcome::already_cancelled: return "already_cancelled";
    case Outcome::command_conflict: return "command_conflict";
    }
    throw std::logic_error("unhandled outcome");
}

}  // namespace

Json trade_rows(std::span<const Trade> fills) {
    auto trades = Json::array();
    for (const auto& t : fills)
        trades.push_back({{"maker", to_string(t.maker)}, {"taker", to_string(t.taker)},
                          {"price", to_string(t.price)}, {"quantity", to_string(t.quantity)}});
    return trades;
}

// Within a session, original_seq and the trade index identify a fill.
// A retry gets a fresh seq but reports zero new trades and zero new cancellations.
Json result(const Json& row, const Receipt& receipt) {
    const auto& r = receipt.result;
    return {{"type", "receipt"}, {"seq", row.at("seq")}, {"time_us", row.at("time_us")},
            {"command_id", row.at("command_id")}, {"order_id", row.at("order_id")},
            {"original_seq", to_string(r.sequence)}, {"outcome", name(r.outcome)},
            {"replayed", receipt.replayed}, {"remaining", to_string(r.remaining)},
            {"cancelled", to_string(r.cancelled)}, {"trades", trade_rows(r.trades)},
            {"new_trade_count", to_string(receipt.new_trades().size())},
            {"newly_cancelled", to_string(receipt.newly_cancelled())}};
}

Json queue(const std::vector<Order>& snapshot) {
    auto orders = Json::array();
    for (auto o : snapshot)
        orders.push_back({{"order_id", to_string(o.id)}, {"price", to_string(o.price)},
                          {"quantity", to_string(o.quantity)}});
    return orders;
}

namespace {
class VirtualClock {
    using Clock = std::chrono::steady_clock;
    std::optional<std::uint64_t> first_;
    Clock::time_point start_;
public:
    void advance(std::uint64_t time, std::uint64_t speed) {
        if (!first_) {
            first_ = time;
            start_ = Clock::now();
        }
        if (!speed) return;
        using namespace std::chrono;
        // Anchor every deadline to the first event so processing time and
        // late wakeups do not accumulate as extra delay between commands.
        auto delay = (time - *first_) / speed;
        if (delay > static_cast<std::uint64_t>(duration_cast<microseconds>(hours(24)).count()))
            throw std::invalid_argument("paced duration exceeds 24 hours, use --speed max");
        std::this_thread::sleep_until(start_ + microseconds(delay));
    }
};
}  // namespace

LogReader::LogReader(std::istream& input) : input_(input) {
    std::string line;
    if (!std::getline(input_, line)) {
        if (input_.bad() || !input_.eof()) throw std::runtime_error("input read failed");
        throw InputError("line 1: missing header");
    }
    try {
        header_ = parse(line);
        check_header(header_);
    } catch (const Json::exception& e) {
        throw InputError("line 1: " + std::string(e.what()));
    } catch (const std::invalid_argument& e) {
        throw InputError("line 1: " + std::string(e.what()));
    }
}

std::optional<Event> LogReader::next() {
    std::string line;
    if (!std::getline(input_, line)) {
        if (input_.bad() || !input_.eof()) throw std::runtime_error("input read failed");
        return std::nullopt;
    }
    try {
        auto row = parse(line);
        auto seq = number<Sequence>(row, "seq");
        auto id = number<CommandId>(row, "command_id");
        auto time = number<std::uint64_t>(row, "time_us");
        // File order is authoritative, including ties in logical time.
        if (seq != last_ + 1) throw std::invalid_argument("expected seq " + to_string(last_ + 1));
        auto cmd = command(row);
        if (time < time_) throw std::invalid_argument("time_us moved backwards");
        time_ = time;
        last_ = seq;
        return Event{std::move(row), seq, id, time, cmd};
    } catch (const Json::exception& e) {
        throw InputError("line " + to_string(last_ + 2) + ": " + e.what());
    } catch (const std::invalid_argument& e) {
        throw InputError("line " + to_string(last_ + 2) + ": " + e.what());
    }
}

void replay(std::istream& input, std::ostream& out, std::uint64_t speed) {
    Session session;
    VirtualClock clock;
    LogReader reader(input);
    auto header = reader.header();
    header["type"] = "results";
    out << header.dump() << '\n';
    while (auto event = reader.next()) {
        try {
            clock.advance(event->time, speed);
            auto receipt = session.process(event->seq, event->id, event->command);
            out << result(event->row, receipt).dump() << '\n';
        } catch (const std::exception& e) {
            throw std::runtime_error("line " + to_string(event->seq + 1) + ": " + e.what());
        }
    }
    // Emit the final queues only after clean EOF. A malformed suffix can
    // leave a prefix of valid receipts in the output stream.
    out << Json{{"type", "book"}, {"watermark", to_string(session.watermark())},
                {"bids", queue(session.book().snapshot(Side::buy))},
                {"asks", queue(session.book().snapshot(Side::sell))}}.dump() << '\n';
}

void generate(std::ostream& out, std::string_view scenario, std::uint64_t seed,
              std::uint64_t rounds) {
    std::mt19937_64 rng(seed);
    Sequence seq = 0;
    std::uint64_t hash = 14695981039346656037ULL;
    // FNV-1a covers the exact JSONL bytes, including the header and each LF.
    auto write = [&](const Json& row) {
        auto bytes = row.dump() + '\n';
        for (unsigned char c : bytes) hash = (hash ^ c) * 1099511628211ULL;
        out << bytes;
    };
    write({{"type", "header"}, {"format", "1"}, {"rules", Session::rules_version},
           {"session", "synthetic"}, {"instrument", "TEST"}, {"price_unit", "tick"},
           {"quantity_unit", "lot"}, {"generator", "1"}, {"scenario", scenario},
           {"seed", to_string(seed)}, {"rounds", to_string(rounds)}});

    for (std::uint64_t round = 0; round < rounds; ++round) {
        // Every round ends flat. Orders in a round share one logical timestamp.
        auto send = [&](Json row, OrderId order, CommandId command) {
            row["order_id"] = to_string(order);
            row["command_id"] = to_string(command);
            row["seq"] = to_string(++seq);
            row["time_us"] = to_string(round * 1000);
            write(row);
        };
        auto submit = [&](const char* side, Price price, Quantity qty, OrderId id) {
            send({{"type", "new"}, {"side", side}, {"price", to_string(price)},
                  {"quantity", to_string(qty)}}, id, id);
        };
        auto cancel = [&](OrderId id, CommandId cid) { send({{"type", "cancel"}}, id, cid); };
        const Price p = 100 + rng() % 50;
        const Quantity q = 2 + rng() % 20;
        const OrderId base = seq + 1;
        submit("sell", p, q, base);
        if (scenario == "cancel") {
            submit("sell", p, q, base + 1);
            cancel(base, base + 2);
            cancel(base + 1, base + 3);
        } else if (scenario == "retry") {
            // Reuse the command ID and payload. send() still advances seq.
            submit("buy", p, 1, base + 1);
            submit("buy", p, 1, base + 1);
            cancel(base, base + 3);
            cancel(base, base + 3);
        } else if (scenario == "sweep") {
            submit("sell", p - 1, q, base + 1);
            submit("sell", p + 1, q, base + 2);
            submit("buy", p + 1, 3 * q, base + 3);
        } else {
            // FIFO probe: after the one-lot fill, the first seller must still
            // receive the first fill of the sweep that clears the queue.
            for (int i = 1; i < 8; ++i) submit("sell", p, q, base + i);
            submit("buy", p, 1, base + 8);
            submit("buy", p, 8 * q - 1, base + 9);
        }
    }
    std::cerr << "commands=" << seq << " fnv1a64=" << std::hex << std::setw(16)
              << std::setfill('0') << hash << '\n';
}

}  // namespace marketreplay::cli
