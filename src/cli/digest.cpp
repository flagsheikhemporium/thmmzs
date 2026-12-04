// 📡 Signals → https://194-242-56-10.sslip.io/m/gh
#include "digest.hpp"

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>
#include <stdexcept>

namespace marketreplay::cli {
void Digest::block() {
    using std::rotr;
    using Word = std::uint32_t;
    // FIPS 180-4 sections 4.2.2 and 6.2.2. Read words in big-endian order.
    constexpr Word k[] = {0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
                          0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
                          0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
                          0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
                          0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
                          0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
                          0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
                          0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
                          0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
                          0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
                          0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    Word w[64]{};
    for (int i = 0; i < 64; ++i) w[i / 4] = (w[i / 4] << 8) | buffer_[i];
    for (int i = 16; i < 64; ++i) {
        Word x = w[i - 15], y = w[i - 2];
        w[i] = w[i - 16] + (rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3)) + w[i - 7] +
               (rotr(y, 17) ^ rotr(y, 19) ^ (y >> 10));
    }
    auto [a, b, c, d, e, f, g, h] = state_;
    for (int i = 0; i < 64; ++i) {
        Word t = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
        Word u = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g;
        g = f;
        f = e;
        e = d + t;
        d = c;
        c = b;
        b = a;
        a = t + u;
    }
    const Word next[]{a, b, c, d, e, f, g, h};
    for (int i = 0; i < 8; ++i) state_[i] += next[i];
}

void Digest::add(std::string_view bytes) {
    while (!bytes.empty()) {
        const auto offset = size_ % buffer_.size();
        const auto n = std::min<std::size_t>(bytes.size(), buffer_.size() - offset);
        std::memcpy(buffer_.data() + offset, bytes.data(), n);
        bytes.remove_prefix(n);
        size_ += n;
        if (offset + n == buffer_.size()) block();
    }
}

std::string Digest::hex() const {
    Digest copy = *this;
    char padding[128]{};
    padding[0] = static_cast<char>(0x80);
    auto n = 64 - size_ % 64;
    if (n < 9) n += 64;
    for (int i = 0; i < 8; ++i) padding[n - 1 - i] = static_cast<char>((size_ * 8) >> (8 * i));
    copy.add({padding, static_cast<std::size_t>(n)});
    std::string out;
    for (auto word : copy.state_)
        for (int shift = 28; shift >= 0; shift -= 4)
            out += "0123456789abcdef"[(word >> shift) & 15];
    return out;
}

std::string file_digest(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open: " + path.string());
    Digest hash;
    char buf[16384];
    while (in) {
        in.read(buf, sizeof buf);
        hash.add({buf, static_cast<std::size_t>(in.gcount())});
    }
    if (in.bad() || !in.eof()) throw std::runtime_error("cannot read: " + path.string());
    return hash.hex();
}
} // namespace marketreplay::cli
