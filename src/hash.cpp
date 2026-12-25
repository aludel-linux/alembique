#include "hash.hpp"

#include <array>
#include <bit>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <unistd.h>

namespace rp {
namespace {
std::string hex(const uint8_t* p, size_t n) {
    static const char d[] = "0123456789abcdef";
    std::string r;
    for (size_t i = 0; i < n; ++i) r += d[p[i] >> 4], r += d[p[i] & 15];
    return r;
}
// Feeds whole blocks to T::block and keeps the rest.
template <class T, size_t B> struct Blocks {
    uint8_t buf[B];
    size_t have = 0;
    uint64_t total = 0;
    void add(const uint8_t* p, size_t n) {
        total += n;
        if (have) {
            size_t k = std::min(B - have, n);
            std::memcpy(buf + have, p, k);
            have += k, p += k, n -= k;
            if (have < B) return;
            static_cast<T*>(this)->block(buf);
            have = 0;
        }
        for (; n >= B; p += B, n -= B) static_cast<T*>(this)->block(p);
        std::memcpy(buf, p, n);
        have = n;
    }
    void pad(size_t length_bytes, bool big) {
        uint64_t bits = total * 8;
        uint8_t one = 0x80, zero = 0;
        add(&one, 1);
        while (have != B - length_bytes) add(&zero, 1);
        uint8_t l[16] = {};
        for (int i = 0; i < 8; ++i)
            if (big) l[length_bytes - 1 - i] = bits >> (8 * i);
            else l[i] = bits >> (8 * i);
        add(l, length_bytes);
    }
};

struct Md5 : Blocks<Md5, 64> {
    uint32_t s[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    void block(const uint8_t* p) {
        static const auto k = [] {
            std::array<uint32_t, 64> t;
            for (int i = 0; i < 64; ++i) t[i] = uint32_t(std::floor(std::fabs(std::sin(double(i + 1))) * 4294967296.0));
            return t;
        }();
        static constexpr int r[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
        uint32_t w[16];
        std::memcpy(w, p, 64);
        auto [a, b, c, d] = std::array{s[0], s[1], s[2], s[3]};
        for (int i = 0; i < 64; ++i) {
            uint32_t f;
            int g;
            switch (i / 16) {
            case 0: f = (b & c) | (~b & d), g = i; break;
            case 1: f = (d & b) | (~d & c), g = (5 * i + 1) & 15; break;
            case 2: f = b ^ c ^ d, g = (3 * i + 5) & 15; break;
            default: f = c ^ (b | ~d), g = (7 * i) & 15;
            }
            uint32_t t = d;
            d = c, c = b;
            b += std::rotl(a + f + k[i] + w[g], r[i / 16][i & 3]);
            a = t;
        }
        s[0] += a, s[1] += b, s[2] += c, s[3] += d;
    }
    std::string end() {
        pad(8, false);
        return hex(reinterpret_cast<uint8_t*>(s), 16);
    }
};

// The constants of SHA-2 are fractional parts of roots of primes; integer arithmetic gets them exactly.
constexpr std::array<uint64_t, 80> primes = [] {
    std::array<uint64_t, 80> r{};
    int n = 0;
    for (uint64_t c = 2; n < 80; ++c) {
        bool ok = true;
        for (int i = 0; i < n; ++i) ok = ok && c % r[i];
        if (ok) r[n++] = c;
    }
    return r;
}();
using u128 = unsigned __int128;
// Compares x^3 with p * 2^192 where x has 64 fractional bits; x < 2^67.
bool cube_fits(u128 x, uint64_t p) {
    uint64_t lo = uint64_t(x), hi = uint64_t(x >> 64);
    // x^2 as four 64-bit limbs, then times x.
    auto mul = [](const std::array<uint64_t, 5>& a, uint64_t m, std::array<uint64_t, 5>& out, int shift) {
        u128 carry = 0;
        for (int i = 0; i + shift < 5; ++i) {
            carry += u128(a[i]) * m + out[i + shift];
            out[i + shift] = uint64_t(carry);
            carry >>= 64;
        }
    };
    std::array<uint64_t, 5> a{lo, hi, 0, 0, 0}, sq{}, cu{};
    mul(a, lo, sq, 0), mul(a, hi, sq, 1);
    mul(sq, lo, cu, 0), mul(sq, hi, cu, 1);
    return cu[4] == 0 && (cu[3] < p);
}
uint64_t root_fraction(uint64_t p, bool cube) {
    u128 x = 0;
    for (int b = 67; b >= 0; --b) {
        u128 t = x | (u128(1) << b);
        bool fits;
        if (cube) {
            fits = cube_fits(t, p);
        } else { // t^2 < p * 2^128, with t < 2^69: compare through the high part
            uint64_t lo = uint64_t(t), hi = uint64_t(t >> 64);
            u128 mid = u128(lo) * hi * 2 + (u128(lo) * lo >> 64);
            u128 top = u128(hi) * hi + (mid >> 64);
            fits = top < p;
        }
        if (fits) x = t;
    }
    return uint64_t(x);
}
const std::array<uint64_t, 80>& sha_k() {
    static const auto t = [] {
        std::array<uint64_t, 80> r;
        for (int i = 0; i < 80; ++i) r[i] = root_fraction(primes[i], true);
        return r;
    }();
    return t;
}
const std::array<uint64_t, 8>& sha_h() {
    static const auto t = [] {
        std::array<uint64_t, 8> r;
        for (int i = 0; i < 8; ++i) r[i] = root_fraction(primes[i], false);
        return r;
    }();
    return t;
}

template <class W, size_t B, int R> struct Sha2 : Blocks<Sha2<W, B, R>, B> {
    W s[8], k[R];
    Sha2() {
        constexpr int shift = 64 - sizeof(W) * 8;
        for (int i = 0; i < 8; ++i) s[i] = W(sha_h()[i] >> shift);
        for (int i = 0; i < R; ++i) k[i] = W(sha_k()[i] >> shift);
    }
    void block(const uint8_t* p) {
        constexpr bool big = sizeof(W) == 8;
        W w[R];
        std::memcpy(w, p, B);
        for (int i = 0; i < 16; ++i) w[i] = std::byteswap(w[i]);
        for (int i = 16; i < R; ++i) {
            W x = w[i - 15], y = w[i - 2];
            W a = big ? std::rotr(x, 1) ^ std::rotr(x, 8) ^ (x >> 7) : std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3);
            W b = big ? std::rotr(y, 19) ^ std::rotr(y, 61) ^ (y >> 6) : std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10);
            w[i] = w[i - 16] + a + w[i - 7] + b;
        }
        W v[8];
        std::memcpy(v, s, sizeof v);
        for (int i = 0; i < R; ++i) {
            W e = v[4], a = v[0];
            W s1 = big ? std::rotr(e, 14) ^ std::rotr(e, 18) ^ std::rotr(e, 41) : std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25);
            W s0 = big ? std::rotr(a, 28) ^ std::rotr(a, 34) ^ std::rotr(a, 39) : std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22);
            W t1 = v[7] + s1 + ((e & v[5]) ^ (~e & v[6])) + k[i] + w[i];
            W t2 = s0 + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
            for (int j = 7; j > 0; --j) v[j] = v[j - 1];
            v[4] += t1;
            v[0] = t1 + t2;
        }
        for (int i = 0; i < 8; ++i) s[i] += v[i];
    }
    std::string end() {
        this->pad(B / 8, true);
        for (W& x : s) x = std::byteswap(x);
        return hex(reinterpret_cast<uint8_t*>(s), sizeof s);
    }
};
using Sha256 = Sha2<uint32_t, 64, 64>;
using Sha512 = Sha2<uint64_t, 128, 80>;

struct Blake2b {
    uint64_t h[8];
    uint8_t buf[128];
    size_t have = 0;
    uint64_t total = 0;
    Blake2b() {
        for (int i = 0; i < 8; ++i) h[i] = sha_h()[i];
        h[0] ^= 0x01010000 ^ 64;
    }
    void block(const uint8_t* p, bool last) {
        static constexpr uint8_t sg[10][16] = {
            {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
            {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4}, {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
            {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}, {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
            {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}, {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
            {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5}, {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};
        uint64_t m[16], v[16];
        std::memcpy(m, p, 128);
        for (int i = 0; i < 8; ++i) v[i] = h[i], v[i + 8] = sha_h()[i];
        v[12] ^= total;
        if (last) v[14] = ~v[14];
        auto g = [&](int a, int b, int c, int d, uint64_t x, uint64_t y) {
            v[a] += v[b] + x, v[d] = std::rotr(v[d] ^ v[a], 32), v[c] += v[d], v[b] = std::rotr(v[b] ^ v[c], 24);
            v[a] += v[b] + y, v[d] = std::rotr(v[d] ^ v[a], 16), v[c] += v[d], v[b] = std::rotr(v[b] ^ v[c], 63);
        };
        for (int r = 0; r < 12; ++r) {
            auto& s = sg[r % 10];
            g(0, 4, 8, 12, m[s[0]], m[s[1]]), g(1, 5, 9, 13, m[s[2]], m[s[3]]);
            g(2, 6, 10, 14, m[s[4]], m[s[5]]), g(3, 7, 11, 15, m[s[6]], m[s[7]]);
            g(0, 5, 10, 15, m[s[8]], m[s[9]]), g(1, 6, 11, 12, m[s[10]], m[s[11]]);
            g(2, 7, 8, 13, m[s[12]], m[s[13]]), g(3, 4, 9, 14, m[s[14]], m[s[15]]);
        }
        for (int i = 0; i < 8; ++i) h[i] ^= v[i] ^ v[i + 8];
    }
    void add(const uint8_t* p, size_t n) {
        while (n) { // the last block must stay in the buffer until the end
            if (have == 128) total += 128, block(buf, false), have = 0;
            size_t k = std::min<size_t>(128 - have, n);
            std::memcpy(buf + have, p, k);
            have += k, p += k, n -= k;
        }
    }
    std::string end() {
        total += have;
        std::memset(buf + have, 0, 128 - have);
        block(buf, true);
        return hex(reinterpret_cast<uint8_t*>(h), 64);
    }
};

struct All {
    unsigned which;
    Md5 md5;
    std::unique_ptr<Sha256> s256;
    std::unique_ptr<Sha512> s512;
    std::unique_ptr<Blake2b> b2;
    uint64_t size = 0;
    explicit All(unsigned w) : which(w) {
        if (w & SHA256) s256 = std::make_unique<Sha256>();
        if (w & SHA512) s512 = std::make_unique<Sha512>();
        if (w & BLAKE2B) b2 = std::make_unique<Blake2b>();
    }
    void add(const uint8_t* p, size_t n) {
        size += n;
        if (which & MD5) md5.add(p, n);
        if (s256) s256->add(p, n);
        if (s512) s512->add(p, n);
        if (b2) b2->add(p, n);
    }
    Digests end() {
        Digests d;
        d.size = size;
        if (which & MD5) d.md5 = md5.end();
        if (s256) d.sha256 = s256->end();
        if (s512) d.sha512 = s512->end();
        if (b2) d.blake2b = b2->end();
        return d;
    }
};
} // namespace

Digests digest(sv data, unsigned which) {
    All a(which);
    a.add(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    return a.end();
}
std::optional<Digests> digest_file(const std::string& path, unsigned which) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    All a(which);
    auto buf = std::make_unique<uint8_t[]>(1 << 18);
    ssize_t n;
    while ((n = read(fd, buf.get(), 1 << 18)) != 0) {
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            close(fd);
            return {};
        }
        a.add(buf.get(), n);
    }
    close(fd);
    return a.end();
}
std::string md5_file(const std::string& path) {
    auto d = digest_file(path, MD5);
    return d ? d->md5 : std::string();
}
} // namespace rp
