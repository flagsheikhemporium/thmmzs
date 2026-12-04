#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace marketreplay::cli {
// Incremental SHA-256 for reproducible evidence fingerprints.
class Digest {
    std::array<std::uint32_t, 8> state_{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<unsigned char, 64> buffer_{};
    std::uint64_t size_ = 0;
    void block();

  public:
    void add(std::string_view bytes);
    std::string hex() const;
};
std::string file_digest(const std::filesystem::path& path);
} // namespace marketreplay::cli
