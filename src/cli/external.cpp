// 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
#include "channel.hpp"
#include "log.hpp"

#include <algorithm>
#include <deque>
#include <fstream>

namespace marketreplay::cli {
namespace {
using Batch = std::vector<Event>;

// Distinguish a broken wire contract (exit 3) from a valid but different
// matching decision (exit 1). Values, order and multiplicity are compared later.
template <typename T> void numeric(const Json& value, const char* field) {
    if (!value.is_string())
        throw std::runtime_error(std::string(field) + ": expected decimal string");
    decimal<T>(value.get_ref<const std::string&>(), field);
}

const Json& array_field(const Json& object, const char* key) {
    const auto& values = object.at(key);
    if (!values.is_array()) throw std::runtime_error(std::string(key) + ": expected array");
    return values;
}

void validate_trades(const Json& object) {
    for (const auto& trade : array_field(object, "trades")) {
        numeric<OrderId>(trade.at("maker"), "maker");
        numeric<OrderId>(trade.at("taker"), "taker");
        numeric<Price>(trade.at("price"), "price");
        numeric<Quantity>(trade.at("quantity"), "quantity");
    }
}

void validate_view(const Json& view, std::string_view mode) {
    if (mode == "trades") return validate_trades(view);
    for (auto side : {"asks", "bids"}) {
        for (const auto& row : array_field(view, side)) {
            numeric<Price>(row.at("price"), "price");
            numeric<Quantity>(row.at("quantity"), "quantity");
            if (mode == "full") numeric<OrderId>(row.at("order_id"), "order_id");
        }
    }
    if (mode == "aggregate") return;
    for (const auto& id : array_field(view, "active_ids")) numeric<OrderId>(id, "active_ids");
    const auto& receipt = view.at("receipt");
    if (receipt.at("type") != "receipt" || !receipt.at("replayed").is_boolean() ||
        !receipt.at("outcome").is_string())
        throw std::runtime_error("invalid receipt type, replayed flag or outcome");
    for (auto key : {"seq", "original_seq", "time_us", "command_id", "order_id", "new_trade_count"})
        numeric<std::uint64_t>(receipt.at(key), key);
    for (auto key : {"remaining", "cancelled", "newly_cancelled"})
        numeric<Quantity>(receipt.at(key), key);
    validate_trades(receipt);
}

class Adapter {
    std::string executable_, path_, mode_;
    unsigned batch_, timeout_;
    AdapterInfo* info_;
    std::unique_ptr<Channel> channel_;
    std::deque<Observation> pending_;
    bool restarted_ = false;
    Sequence confirmed_ = 0;
    static constexpr std::uint64_t basis = 14695981039346656037ULL;
    std::uint64_t fingerprint_ = basis;

    void start(const Json& header) {
        channel_ = std::make_unique<Channel>(executable_, timeout_,
                                              info_ ? info_->deadline : Deadline::max());
        auto ready = channel_->exchange(
            {{"type", "hello"}, {"protocol", "1"}, {"mode", mode_}, {"header", header}});
        const auto& modes = ready.at("modes");
        if (ready.at("type") != "ready" || ready.at("protocol") != "1" ||
            ready.at("reset") != true || ready.at("durable") != false || !modes.is_array())
            throw std::runtime_error("incompatible adapter capabilities");
        const bool compatible = ready.at("format") == header.at("format") &&
                                ready.at("rules") == header.at("rules");
        const bool supported = std::find(modes.begin(), modes.end(), mode_) != modes.end();
        if (!info_) {
            if (!compatible || !supported)
                throw std::runtime_error("incompatible adapter capabilities");
            return;
        }

        // Explain and shrink negotiate coverage. A broken promise after negotiation
        // is an error, even if the missing mode was originally optional.
        if (modes.empty() || !ready.at("format").is_string() || !ready.at("rules").is_string() ||
            !std::all_of(modes.begin(), modes.end(), [](const Json& m) { return m.is_string(); }))
            throw std::runtime_error("invalid adapter handshake");
        if (!info_->modes.is_null() &&
            (!compatible || !std::is_permutation(modes.begin(), modes.end(),
                                                  info_->modes.begin(), info_->modes.end())))
            throw std::runtime_error("adapter capabilities or rules changed");
        if (!compatible) throw Incompatible("adapter format or rules differ");
        info_->modes = modes;
        if (!supported) throw Incompatible("adapter does not offer " + mode_);
    }

    Batch read(LogReader& reader, Sequence limit) const {
        Batch batch;
        while (batch.size() < batch_ && batch.size() < limit) {
            auto event = reader.next();
            if (!event) break;
            batch.push_back(std::move(*event));
        }
        return batch;
    }

    Json send(const Batch& batch, std::uint64_t& fingerprint) {
        Json rows = Json::array();
        for (const auto& event : batch) rows.push_back(event.row);
        auto reply = channel_->exchange({{"type", "batch"}, {"events", rows}}, [&] {
            if (info_) info_->sent = batch.back().seq;
        });
        auto& items = reply.at("items");
        if (reply.at("type") != "applied" || !items.is_array() || items.size() != batch.size())
            throw std::runtime_error("invalid adapter acknowledgement");
        for (std::size_t i = 0; i < batch.size(); ++i) {
            auto& item = items.at(i);
            try {
                if (item.at("seq") != batch[i].row.at("seq"))
                    throw std::runtime_error("out-of-order sequence");
                validate_view(item.at("view"), mode_);
            } catch (const std::exception& e) {
                throw std::runtime_error("invalid adapter observation at seq " +
                                         std::to_string(batch[i].seq) + ": " + e.what());
            }
        }
        // Keep a bounded accidental-drift check, not a history of every book.
        for (const auto& bytes : {rows.dump(), items.dump()})
            for (unsigned char c : bytes) fingerprint = (fingerprint ^ c) * 1099511628211ULL;
        return std::move(items);
    }

    void reconnect(const Json& header) {
        channel_.reset();
        if (restarted_) throw std::runtime_error("adapter restart budget exhausted");
        restarted_ = true;
        std::ifstream file(path_, std::ios::binary);
        LogReader prefix(file);
        if (prefix.header() != header) throw std::runtime_error("adapter input header changed");
        start(header);
        auto hash = basis;
        // Only fully delivered batches enter this prefix. Rebuild from zero
        // without sending historical receipts or trades to the caller again.
        for (Sequence left = confirmed_; left;) {
            auto batch = read(prefix, left);
            if (batch.empty()) throw std::runtime_error("adapter input shortened");
            send(batch, hash);
            left -= batch.size();
        }
        if (hash != fingerprint_) throw std::runtime_error("adapter prefix changed on restart");
    }

  public:
    Adapter(std::string executable, std::string path, std::string mode, unsigned batch,
            unsigned timeout, AdapterInfo* info)
        : executable_(std::move(executable)), path_(std::move(path)), mode_(std::move(mode)),
          batch_(batch), timeout_(timeout), info_(info) {}

    void finish() {
        channel_->finish();
    }

    std::optional<Observation> next(LogReader& reader) {
        if (pending_.empty()) {
            if (!channel_) start(reader.header());
            auto batch = read(reader, batch_);
            if (batch.empty()) {
                channel_->finish();
                return std::nullopt;
            }
            Json items;
            for (;;) {
                try {
                    items = send(batch, fingerprint_);
                    break;
                } catch (const Disconnected&) {
                    // A repetition must observe one process, without hidden retries.
                    if (info_) throw;
                    reconnect(reader.header());
                }
            }
            confirmed_ = batch.back().seq;
            for (std::size_t i = 0; i < batch.size(); ++i)
                pending_.push_back({std::move(batch[i]), std::move(items[i].at("view"))});
        }
        auto item = std::move(pending_.front());
        pending_.pop_front();
        return item;
    }
};
} // namespace

ViewSource external_source(std::string executable, std::string path, std::string mode,
                           unsigned batch, unsigned timeout_ms, AdapterInfo* info) {
    if (!batch || batch > 64) throw std::invalid_argument("batch-size must be in 1..64");
    if (!timeout_ms || timeout_ms > 60000)
        throw std::invalid_argument("timeout-ms must be in 1..60000");
    auto adapter = std::make_shared<Adapter>(std::move(executable), std::move(path),
                                             std::move(mode), batch, timeout_ms, info);
    if (info)
        info->finish = [adapter] { adapter->finish(); };
    return [adapter](LogReader& reader) { return adapter->next(reader); };
}
} // namespace marketreplay::cli
