#pragma once
#include "host.hpp"
#include "machine.hpp"
#include "util.hpp"

#include <map>

namespace rp {
// The whole system described in one file, /etc/alembique/system.conf.
struct Description {
    struct Line {
        std::string atom;
        std::vector<std::string> use, keywords, licenses, env; // use: as in package.use, "VAR:" included
        bool plain() const { return use.empty() && keywords.empty() && licenses.empty() && env.empty(); }
    };
    Machine machine;
    Host host; // everything that is no package
    std::set<std::string> hosts; // computers that have sections of their own
    std::vector<std::string> use, mask, unmask, sets;
    std::vector<Line> packages; // wanted, with their settings
    std::set<std::string> here; // packages for a section of this computer (machine.host)
    std::vector<Line> settings; // for packages that only come along
    // What alm chose for packages that only come along: file below /etc/portage, line, and who needs it.
    struct Chosen {
        std::string file, line, reason;
    };
    std::vector<Chosen> chosen;
    // [base]: /etc/alembique/base.conf, which keeps the system proper apart from everything else.
    bool base = false;
    std::vector<std::string> base_repos, base_atoms;
    std::string base_text() const; // as in that file
    std::vector<std::string> errors;
    std::string text() const; // as a file, every name in full
    // What belongs into the files below /etc/portage, by name.
    std::map<std::string, std::string> portage() const;
};
// `host`: sections named [packages @HOST] count only there.
Description parse_description(const std::string& file, const std::string& host);
// What was installed or removed by hand is wanted, or not any more: the description follows the world file, so that the two
// never say different things. Comments and the order of the file stay. Atoms as in the world file, sets as @NAME.
struct Wanted {
    std::vector<std::string> added, removed;
    std::vector<std::pair<std::string, std::string>> renamed;
};
std::vector<std::string> describe(const Wanted& w, const std::string& file, const std::string& host); // what was done, in words
void describe(const Wanted& w, const std::string& root); // in /etc/alembique/system.conf, if there is one; says what it did
// Lines of the user's own make.conf that do not count, since the description says something else: "LINE NAME=VALUE", what counts.
std::vector<std::pair<std::string, std::string>> overruled(const std::string& own, const Machine::Values& vars, const std::vector<std::string>& use);
int system_command(const std::vector<std::string>& args);
} // namespace rp
