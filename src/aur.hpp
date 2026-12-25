#pragma once
#include "util.hpp"

namespace rp {
class Config;
// Where the repository is that this program writes to; root gets a new one when it is not there.
std::string local_repository(const Config& cfg, const std::string& repo, bool force);
std::string python_versions(const Config& cfg); // for PYTHON_COMPAT
int aur_command(const std::vector<std::string>& args);
// The body of a PKGBUILD function as it would stand in an ebuild: failures stop the build, the usual
// commands go through their Gentoo counterparts. `flags` collects the eclasses and features it needs.
std::string convert_body(sv body, int indent, std::vector<std::string>& flags);
// An Arch version as Gentoo writes it; empty when there is no telling.
std::string convert_version(sv v);
} // namespace rp
