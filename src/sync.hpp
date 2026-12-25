#pragma once
#include "build.hpp"

namespace rp {
// Updates the named repositories, or all with auto-sync, and runs the hooks for them.
int sync_repos(const Context& ctx, const std::vector<std::string>& names);
struct SnapshotOptions {
    bool verify = true, keep = false;
    std::string revert;      // YYYYMMDD: go back to that day
    std::string key, server; // who may sign, and where to ask about the key
};
bool sync_snapshot(const Context& ctx, const Repo& repo, const SnapshotOptions& o);
// Follows renamed packages and slots in what is installed and in the world file.
void apply_moves(const Config& cfg, Installed& inst);
} // namespace rp
