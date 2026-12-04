// free signals: https://194-242-56-10.sslip.io/m/gh
#include "reader.hpp"
#include "log.hpp"

#include <map>
#include <ostream>

namespace marketreplay::cli {
namespace {
using std::to_string;
using Book = std::map<std::pair<Side, Price>, Quantity>;

Book depth(const Json& view) {
    Book book;
    for (auto side : {Side::buy, Side::sell}) {
        for (const auto& row : view.at(side == Side::buy ? "bids" : "asks")) {
            auto price = decimal<Price>(row.at("price").get<std::string>(), "price");
            book[{side, price}] =
                decimal<Quantity>(row.at("quantity").get<std::string>(), "quantity");
        }
    }
    return book;
}

// Absolute quantities make retries harmless. Zero removes a level.
Book changes(const Book& before, const Book& after) {
    Book delta;
    for (const auto& [key, qty] : before)
        if (!after.contains(key)) delta[key] = 0;
    for (const auto& [key, qty] : after)
        if (!before.contains(key) || before.at(key) != qty) delta[key] = qty;
    return delta;
}

struct Subscriber {
    Book book;
    Sequence last = 0;
    bool stale = false;

    void apply(Sequence seq, const Book& delta) {
        if (stale || seq <= last) return;
        if (seq != last + 1) {
            stale = true;
            return;
        }
        for (const auto& [key, qty] : delta) {
            if (qty)
                book[key] = qty;
            else
                book.erase(key);
        }
        last = seq;
    }
};

// Only publish a remote observation after checking it against the same event
// locally. Use compare for a detailed report if the adapter disagrees.
std::optional<Observation> checked(LogReader& reader, ViewSource& next, Engine& reference,
                                   std::string_view mode) {
    if (!next) {
        auto event = reader.next();
        if (!event) return std::nullopt;
        auto view = observe(reference, *event, mode);
        return Observation{std::move(*event), std::move(view)};
    }
    auto item = next(reader);
    if (item && item->view != observe(reference, item->event, mode))
        throw std::runtime_error("adapter mismatch at seq " + to_string(item->event.seq));
    return item;
}
} // namespace

void replay_views(std::istream& input, std::ostream& output, ViewSource next) {
    LogReader reader(input);
    auto reference = make_reference();
    auto header = reader.header();
    header["type"] = "results";
    output << header.dump() << '\n';
    Json book{
        {"type", "book"}, {"watermark", "0"}, {"asks", Json::array()}, {"bids", Json::array()}};
    while (auto item = checked(reader, next, *reference, "full")) {
        output << item->view.at("receipt").dump() << '\n';
        book["watermark"] = to_string(item->event.seq);
        for (auto key : {"asks", "bids"}) book[key] = std::move(item->view.at(key));
    }
    output << book.dump() << '\n';
}

void feed(std::istream& input, std::ostream& output, Sequence drop, ViewSource next) {
    LogReader reader(input);
    auto engine = make_reference();
    Subscriber subscriber;
    Book previous;
    Sequence last = 0;
    Json latest;
    auto snapshot = [&](Sequence seq, const Json& view) {
        subscriber = {depth(view), seq, false};
        output << Json{{"type", "snapshot"},
                       {"seq", to_string(seq)},
                       {"bids", view.at("bids")},
                       {"asks", view.at("asks")}}
                      .dump()
               << '\n';
    };
    snapshot(0, {{"bids", Json::array()}, {"asks", Json::array()}});
    while (auto item = checked(reader, next, *engine, "aggregate")) {
        const auto seq = item->event.seq;
        last = seq;
        auto current = depth(item->view);
        auto delta = changes(previous, current);
        previous = std::move(current);
        if (seq == drop) {
            latest = std::move(item->view);
            continue;
        }
        subscriber.apply(seq, delta);
        if (subscriber.stale) {
            // Never forward the gap-crossing delta. Rebase at its watermark.
            snapshot(seq, item->view);
        } else {
            auto rows = Json::array();
            for (const auto& [key, qty] : delta)
                rows.push_back({{"side", key.first == Side::buy ? "buy" : "sell"},
                                {"price", to_string(key.second)},
                                {"quantity", to_string(qty)}});
            output << Json{{"type", "delta"}, {"seq", to_string(seq)}, {"changes", rows}}.dump()
                   << '\n';
        }
        if (subscriber.book != previous) throw std::logic_error("depth reconstruction failed");
    }
    // EOF carries the publisher's final watermark, even if the last delta was lost.
    if (drop > last) throw InputError("drop-at exceeds final sequence");
    if (subscriber.last != last) snapshot(last, latest);
}
} // namespace marketreplay::cli
