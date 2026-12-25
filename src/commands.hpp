#pragma once
#include "util.hpp"

namespace rp {
// Entry points of the other programs this binary can be.
const std::vector<std::string>& helper_names();
int helper(const std::string& name, std::vector<std::string> args);
int version_command(const std::vector<std::string>& args); // @ver A -op B
int query_command(const std::vector<std::string>& args);   // @query has_version|best_version ROOT ATOM
int portageq_command(const std::vector<std::string>& args);
int news_command(const std::vector<std::string>& args);
int dispatch_command(const std::vector<std::string>& args);
int webrsync_command(const std::vector<std::string>& args); // emerge-webrsync
int ebuild_command(const std::vector<std::string>& args);
int emerge_command(const std::vector<std::string>& args, bool only_pretend);
} // namespace rp
