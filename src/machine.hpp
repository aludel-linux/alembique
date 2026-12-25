#pragma once
#include "config.hpp"

#include <set>

namespace rp {
// What [system] and [env NAME] of a description say: profile, repositories, sources of binary packages, make.conf,
// files for package.env.
struct Machine {
    struct Source {
        std::string name, uri;                   // uri: an address, or a directory for a repository that is not synced
        std::map<std::string, std::string> opts; // as in repos.conf
        bool local() const { return uri.starts_with("/"); }
        std::string place() const;   // its directory
        std::string address() const; // where it comes from; every listed overlay has a mirror under its name
        std::string text() const;    // as a line of the description
    };
    using Values = std::vector<std::pair<std::string, std::string>>; // NAME, value without the outer quotes; in this order
    bool given = false;  // the description has a [system]
    std::string profile; // "default/linux/amd64/23.0/desktop", or REPOSITORY:PATH
    std::vector<Source> repos;
    std::vector<Source> binhosts; // always with an address
    Values vars;
    std::map<std::string, Values> env;
    std::set<std::string> here; // variables, and binhosts as "binhost NAME", that go into a section of their own, [system @host]
    std::string host;
    std::set<std::string> own_env; // files of the user below /etc/portage/env that say the same already

    // One line of [system]; what is wrong with it, or nothing.
    std::string read(sv line);
    std::string text() const; // [system] and the [env] sections
    void set(const std::string& name, const std::string& value);
    std::string env_name(const std::string& n) const { return env.contains(n) && !own_env.contains(n) ? "alm-system/" + n : n; }
};
// "CC=gcc CXX=g++  # text"; nothing when that is not all there is on the line.
std::optional<Machine::Values> assignments(sv line);
std::string assignment(const std::string& name, const std::string& value);
std::string shell_text(const Machine::Values& v); // one on each line
std::string repos_text(const Machine& m);         // as in repos.conf
std::string binhosts_text(const Machine& m);      // as in binrepos.conf
using Binhosts = std::map<std::string, std::map<std::string, std::string>>; // by name, the options as they are written
Binhosts binhosts_now(const Config& cfg);
// Options that mean the same come out the same, and what is the default is left out.
std::map<std::string, std::string> binhost_meaning(const std::string& name, std::map<std::string, std::string> opts);
std::map<std::string, std::string> binhost_options(const Machine::Source& s);
std::string profile_target(const Machine& m, const Config& cfg); // where make.profile has to point; empty: unknown repository

// What the files of a system say today. `left`: things that do not belong into a description, in words.
Machine machine_now(const Config& cfg, const std::set<std::string>& env_files, std::string& use, std::vector<std::string>& left);
// The variables that say something about the hardware or the disks of one computer.
bool only_here(const std::string& name, const std::string& value);
} // namespace rp
