#pragma once
#include "util.hpp"

namespace rp {
int git_command(const std::vector<std::string>& args);
// What a source tree says about itself: how it is built and which pkg-config modules it asks for.
struct SourceTree {
    std::string system; // cmake, meson, autotools, configure, cargo, go, python, make; empty when there is no telling
    std::string backend; // of Python: setuptools, hatchling, ...
    std::string license, description;
    std::vector<std::string> modules;
    std::vector<std::string> notes;
};
SourceTree look_at_source(const std::string& dir);
// "v1.2.3-rc1" -> "1.2.3_rc1"; empty when a tag does not look like a version.
std::string tag_version(sv tag);
} // namespace rp
