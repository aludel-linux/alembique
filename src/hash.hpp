#pragma once
#include "util.hpp"

namespace rp {
struct Digests {
    std::string md5, sha256, sha512, blake2b; // lower-case hex, only the ones asked for
    uint64_t size = 0;
};
enum : unsigned { MD5 = 1, SHA256 = 2, SHA512 = 4, BLAKE2B = 8 };
Digests digest(sv data, unsigned which);
std::optional<Digests> digest_file(const std::string& path, unsigned which);
std::string md5_file(const std::string& path); // empty when unreadable
} // namespace rp
