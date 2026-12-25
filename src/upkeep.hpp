#pragma once
#include "build.hpp"

#include <map>

namespace rp {
// Notes from the repositories (GLEP 42): new ones that concern this system become unread. Unread ones by repository.
std::map<std::string, int> check_news(const Context& ctx, const Installed& inst, bool update = true);
void tell_about_news(const Context& ctx, const Installed& inst);
} // namespace rp
