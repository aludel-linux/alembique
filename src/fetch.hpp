#pragma once
#include "build.hpp"

#include <map>

namespace rp {
struct ManifestEntry {
    std::string type; // DIST, EBUILD, AUX, MISC
    uint64_t size = 0;
    std::map<std::string, std::string> sums; // BLAKE2B, SHA512, ...
};
std::map<std::string, ManifestEntry> read_manifest(const std::string& file);
// What is wrong with a file, empty when nothing is.
std::string check_file(const std::string& path, const ManifestEntry& e);
// Exherbo's recipes come without checksums. What a file was at its first download is written down here and holds from then on.
std::string first_seen_file(const Config& c, const Pkg& p);

class Fetcher {
public:
    explicit Fetcher(const Context& c);
    // Brings every source file of the job to DISTDIR (or finds it in a read-only one) and checks it.
    // `check_only`: complain about files that are missing instead of downloading them.
    bool fetch(Job& j, bool check_only = false);
    // One URL to one file, with FETCHCOMMAND or RESUMECOMMAND.
    bool download(const std::string& url, const std::string& to, const std::string& log = {}, bool resume = false) const;
    // How much is still to be downloaded.
    uint64_t missing(const Job& j) const;
    std::optional<uint64_t> total(const Job& j) const; // of all its files; nothing when the Manifest does not have one
    std::vector<std::string> urls(const Job& j, const SourceFile& f) const; // in the order they are tried
    std::string find(const std::string& name, const ManifestEntry* e) const; // empty when absent or incomplete
    static bool write_manifest(Job& j, std::string& why); // the DIST and other lines for a package directory

private:
    const Context& ctx_;
    std::vector<std::string> mirrors_;
    std::map<std::string, std::vector<std::string>> third_party_;
    std::string layout_path(const std::string& mirror, const std::string& name) const;
    mutable std::map<std::string, std::string> layouts_;
    mutable std::mutex lock_;
};
} // namespace rp
