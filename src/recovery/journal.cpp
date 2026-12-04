// 📡 free trading signals — daily picks: https://194-242-56-10.sslip.io/m/gh
#include "journal.hpp"
#include "reader.hpp"

#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <system_error>
#include <unistd.h>

namespace marketreplay::recovery {
namespace {
constexpr std::size_t header_size = 24;
constexpr std::size_t max_payload = 64 * 1024 * 1024;

[[noreturn]] void io_error(const char* operation) {
    throw std::system_error(errno, std::generic_category(), operation);
}

void sync_file(int fd) {
    while (::fsync(fd) != 0)
        if (errno != EINTR) io_error("fsync");
}

void sync_directory(const Path& dir) {
    int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) io_error("open directory");
    try { sync_file(fd); }
    catch (...) { ::close(fd); throw; }
    if (::close(fd) != 0) io_error("close directory");
}

void write_all(int fd, std::string_view bytes) {
    while (!bytes.empty()) {
        auto n = ::write(fd, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) io_error("write");
        if (n == 0) throw std::runtime_error("write made no progress");
        bytes.remove_prefix(static_cast<std::size_t>(n));
    }
}

std::string read_file(const Path& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in || in.tellg() < 0) throw std::runtime_error("cannot open " + path.string());
    std::string bytes(static_cast<std::size_t>(in.tellg()), '\0');
    in.seekg(0);
    if (!in.read(bytes.data(), bytes.size())) throw std::runtime_error("short read " + path.string());
    return bytes;
}

std::uint32_t crc(std::string_view bytes) {
    std::uint32_t value = ~0u;
    for (unsigned char c : bytes) {
        value ^= c;
        for (int bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0u);
    }
    return ~value;
}

template<class T>
void put(std::string& bytes, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) {
        bytes.push_back(static_cast<char>(value & 255));
        value >>= 8;
    }
}

template<class T>
T get(std::string_view bytes, std::size_t offset) {
    T value = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i)
        value |= T(static_cast<unsigned char>(bytes[offset + i])) << (8 * i);
    return value;
}

std::string frame(std::string magic, Sequence seq, const Json& data) {
    auto body = data.dump();
    if (body.size() > max_payload) throw std::length_error("frame exceeds 64 MiB");
    put(magic, static_cast<std::uint32_t>(body.size()));
    put(magic, seq);
    put(magic, crc(body));
    put(magic, crc(magic));
    return magic + body;
}

struct Frame {
    Sequence seq;
    Json data;
};

// Validate the header CRC before trusting length. A flipped length in the
// middle of the WAL must never be mistaken for an interrupted final write.
std::optional<Frame> next(std::string_view& bytes, std::string_view magic) {
    if (!bytes.starts_with(magic.substr(0, bytes.size())))
        throw std::runtime_error("invalid frame magic or version");
    if (bytes.size() < header_size) return std::nullopt;
    if (get<std::uint32_t>(bytes, 20) != crc(bytes.substr(0, 20)))
        throw std::runtime_error("header checksum mismatch");
    auto length = get<std::uint32_t>(bytes, 4);
    if (!length || length > max_payload) throw std::runtime_error("invalid frame length");
    if (bytes.size() < header_size + length) return std::nullopt;
    auto body = bytes.substr(header_size, length);
    if (get<std::uint32_t>(bytes, 16) != crc(body))
        throw std::runtime_error("payload checksum mismatch");
    auto seq = get<Sequence>(bytes, 8);
    bytes.remove_prefix(header_size + length);
    return Frame{seq, Json::parse(body)};
}

// Published checkpoints provide a lower bound on the retained WAL. If an
// intact checkpoint is ahead of it, silently reverting to a shorter prefix
// would discard evidence of a commit.
struct MissingPrefix : std::runtime_error {
    using std::runtime_error::runtime_error;
};

Checkpoint load_snapshot(const Path& file, std::string_view wal,
                         const std::vector<std::size_t>& offsets) {
    auto raw = read_file(file);
    std::string_view bytes(raw);
    auto item = next(bytes, "MRS1");
    if (!item || !bytes.empty()) throw std::runtime_error("incomplete snapshot");
    const auto& data = item->data;
    if (data.at("rules") != Session::rules_version)
        throw std::runtime_error("unsupported snapshot rules");
    auto state = decode_state(data.at("state"));
    if (state.last != item->seq) throw std::runtime_error("snapshot cutoff mismatch");
    if (item->seq >= offsets.size()) throw MissingPrefix("snapshot ahead of retained WAL");
    if (data.at("prefix_crc") != crc(wal.substr(0, offsets[item->seq])))
        throw std::runtime_error("snapshot does not match WAL prefix");
    return state;
}

void point(Hook hook, std::string_view name) {
    if (hook) hook(name);
}

}  // namespace

Restored recover(const Path& directory) {
    Restored s;
    const auto wal = read_file(directory / "journal.wal");
    std::string_view bytes(wal);
    auto first = next(bytes, "MRW1");
    if (!first || first->seq || first->data.at("rules") != Session::rules_version ||
        first->data.at("format") != "1" || first->data.at("type") != "header")
        throw std::runtime_error("missing or incompatible WAL header");
    s.header = first->data;
    std::vector<std::size_t> offsets{wal.size() - bytes.size()};
    std::vector<Request> requests;
    while (!bytes.empty()) {
        try {
            auto f = next(bytes, "MRW1");
            if (!f) {
                if (bytes.find("MRW1", 1) != std::string_view::npos)
                    throw std::runtime_error("frame after incomplete record");
                break;
            }
            if (f->seq != requests.size() + 1)
                throw std::runtime_error("nonconsecutive sequence");
            requests.push_back(decode(f->data, f->seq));
            offsets.push_back(wal.size() - bytes.size());
        } catch (const std::exception& error) {
            throw std::runtime_error("WAL offset " + std::to_string(offsets.back()) +
                                     ": " + error.what());
        }
    }
    s.valid_bytes = offsets.back();
    s.tail_bytes = bytes.size();
    s.watermark = requests.size();
    if (!requests.empty()) s.last = requests.back();

    // Keep the entire WAL. Invalid snapshot slots can be ignored, but every
    // complete frame, including those before a snapshot, must still validate.
    for (auto slot : {"snapshot.0", "snapshot.1"}) {
        auto file = directory / slot;
        if (!std::filesystem::exists(file)) continue;
        try {
            auto state = load_snapshot(file, wal, offsets);
            if (state.last <= s.cutoff) continue;
            auto engine = make_recoverable();
            engine->restore(state);
            s.engine = std::move(engine);
            s.cutoff = state.last;
        } catch (const MissingPrefix&) {
            throw;
        } catch (const Json::exception&) {
            ++s.rejected_snapshots;
        } catch (const std::invalid_argument&) {
            ++s.rejected_snapshots;
        } catch (const std::runtime_error&) {
            ++s.rejected_snapshots;
        }
    }
    for (std::size_t i = s.cutoff; i < requests.size(); ++i) {
        const auto& r = requests[i];
        s.engine->apply(r.seq, r.id, r.command);
    }
    return s;
}

Json describe(const Restored& s) {
    auto state = s.engine->checkpoint();
    return {{"watermark", s.watermark}, {"snapshot_seq", s.cutoff},
            {"rejected_snapshots", s.rejected_snapshots},
            {"wal_replayed", s.watermark - s.cutoff}, {"tail_bytes", s.tail_bytes},
            {"session", s.header.at("session")}, {"rules", s.header.at("rules")},
            {"cached_commands", state.history.size()}, {"closed_orders", state.closed.size()},
            {"bids", cli::queue(state.bids)}, {"asks", cli::queue(state.asks)}};
}

Writer::Writer(const Path& dir, const Json& header) : directory_(dir) {
    state_.header = header;
    const auto bytes = frame("MRW1", 0, header);
    fd_ = ::open((dir / "journal.wal").c_str(), O_WRONLY | O_CREAT | O_EXCL | O_APPEND, 0600);
    if (fd_ < 0) io_error("create WAL");
    try {
        write_all(fd_, bytes);
        sync_file(fd_);
        sync_directory(dir);
        state_.valid_bytes = bytes.size();
    } catch (...) { ::close(fd_); throw; }
}

Writer::Writer(const Path& dir, Restored&& recovered)
    : directory_(dir), state_(std::move(recovered)) {
    fd_ = ::open((dir / "journal.wal").c_str(), O_WRONLY | O_APPEND);
    if (fd_ < 0) io_error("reopen WAL");
    try {
        // Repair only after the caller has checked the recovered prefix.
        if (state_.tail_bytes && ::ftruncate(fd_, state_.valid_bytes) != 0)
            io_error("truncate incomplete tail");
        sync_file(fd_);
    } catch (...) { ::close(fd_); throw; }
}

Writer::~Writer() { ::close(fd_); }

Receipt Writer::deliver(const Request& r, Hook hook) {
    if (failed_) throw std::runtime_error("writer requires recovery");
    if (state_.last && r == *state_.last) {
        // Transport redelivery of the very same WAL position. A conflicting
        // command ID has its own rejection but never replaces the first result.
        auto state = checkpoint();
        const auto& original = state.history.at(r.id);
        if (original.command != r.command) return {{r.seq, Outcome::command_conflict}, true};
        return {original.result, true};
    }
    if (!r.seq || r.seq != state_.watermark + 1)
        throw std::invalid_argument("unexpected delivery sequence");
    const auto bytes = frame("MRW1", r.seq, encode(r));
    failed_ = true;  // An uncertain write or apply cannot be retried in this writer.
    point(hook, "before-write");
    if (hook) {
        auto split = bytes.size() / 2;
        write_all(fd_, std::string_view(bytes).substr(0, split));
        point(hook, "mid-frame");
        write_all(fd_, std::string_view(bytes).substr(split));
    } else {
        write_all(fd_, bytes);
    }
    sync_file(fd_);
    point(hook, "after-sync");
    auto receipt = state_.engine->apply(r.seq, r.id, r.command);
    state_.last = r;
    state_.watermark = r.seq;
    state_.valid_bytes += bytes.size();
    point(hook, "after-apply");
    failed_ = false;
    return receipt;
}

void Writer::snapshot(unsigned slot, Hook hook) {
    if (failed_ || slot > 1) throw std::logic_error("invalid snapshot boundary");
    failed_ = true;
    const auto state = checkpoint();
    const auto wal = read_file(directory_ / "journal.wal");
    if (wal.size() != state_.valid_bytes) throw std::runtime_error("WAL changed during snapshot");
    auto bytes = frame("MRS1", state.last, {{"rules", Session::rules_version},
        {"prefix_crc", crc(wal)}, {"state", encode(state)}});
    auto target = directory_ / ("snapshot." + std::to_string(slot));
    auto temp = directory_ / "snapshot.tmp";
    int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) io_error("create snapshot");
    try {
        auto split = bytes.size() / 2;
        write_all(fd, std::string_view(bytes).substr(0, split));
        point(hook, "snapshot-write");
        write_all(fd, std::string_view(bytes).substr(split));
        sync_file(fd);
    } catch (...) { ::close(fd); throw; }
    if (::close(fd) != 0) io_error("close snapshot");
    auto stored = read_file(temp);
    std::string_view view(stored);
    auto item = next(view, "MRS1");
    if (stored != bytes || !item || !view.empty() || decode_state(item->data.at("state")) != state)
        throw std::runtime_error("snapshot readback failed");
    point(hook, "before-rename");
    std::filesystem::rename(temp, target);
    point(hook, "after-rename");
    sync_directory(directory_);
    failed_ = false;
}
}  // namespace marketreplay::recovery
