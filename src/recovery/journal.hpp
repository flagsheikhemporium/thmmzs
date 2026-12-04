#pragma once

#include "marketreplay/checkpoint.hpp"
#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <string>

namespace marketreplay::recovery {
using Json = nlohmann::json;
using Path = std::filesystem::path;
using Hook = std::function<void(std::string_view)>;

struct Request {
    Sequence seq;
    CommandId id;
    Command command;
    bool operator==(const Request&) const = default;
};

struct Restored {
    std::unique_ptr<CheckpointEngine> engine = make_recoverable();
    Json header;
    std::optional<Request> last;
    Sequence cutoff = 0;
    unsigned rejected_snapshots = 0;
    Sequence watermark = 0;
    std::size_t valid_bytes = 0;
    std::size_t tail_bytes = 0;
};

// Recovery has no input stream or access to the parent acknowledgement log.
Restored recover(const Path& directory);
Json describe(const Restored& state);
Json encode(const Request& request);
Request decode(const Json& data, Sequence seq);
Json encode(const Checkpoint& state);
Checkpoint decode_state(const Json& data);
Json encode(const Result& result);

class Writer {
public:
    Writer(const Path& directory, const Json& header);
    Writer(const Path& directory, Restored&& recovered);
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;
    ~Writer();

    Receipt deliver(const Request& request, Hook hook = nullptr);
    void snapshot(unsigned slot, Hook hook = nullptr);
    Checkpoint checkpoint() const { return state_.engine->checkpoint(); }

private:
    Path directory_;
    Restored state_;
    int fd_ = -1;
    bool failed_ = false;
};

}  // namespace marketreplay::recovery
