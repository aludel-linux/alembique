#pragma once
#include "util.hpp"

namespace rp {
bool valid_version(sv v);
// PMS version comparison, revision included: <0, 0, >0.
int vercmp(sv a, sv b);
// Version without its -rN part.
sv strip_revision(sv v);
// "foo-bar-1.2-r3" -> {"foo-bar", "1.2-r3"}; nullopt when there is no version.
std::optional<std::pair<sv, sv>> split_pf(sv pf);
} // namespace rp
