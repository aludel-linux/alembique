#pragma once
#include "util.hpp"

#include <map>
#include <set>
#include <sys/types.h>

namespace rp {
// The part of a description that is no package: [host] [services] [users] [files] [boot] [kernel].
// A section that is not there means "leave that alone"; an empty one means "none of it".
struct Host {
    struct User {
        std::string name, shell, home, comment, uid;
        std::vector<std::string> groups;
    };
    struct File {
        std::string path, text;
        mode_t mode = 0644;
        bool secret() const { return !(mode & 04); }
    };
    std::set<std::string> given;
    std::string name, timezone, keymap;
    std::vector<std::string> locales; // the first one is LANG
    std::vector<std::pair<std::string, std::string>> services; // name, runlevel or "off"
    std::vector<User> users;
    std::vector<File> files;
    std::optional<std::string> args; // of the kernel
    std::string timeout;
    std::vector<std::pair<std::string, std::string>> kernel; // option without CONFIG_, value as in .config; "n": not set

    static bool section(sv name);
    // One line; what is wrong with it, or nothing. `dir`: where files named without a slash in front are.
    std::string read(const std::string& section, sv line, const std::string& dir);
    std::string text() const; // stands on its own: files are in it with what they hold
    bool secret() const;      // not everybody may read it
};

struct HostPlan {
    struct File {
        std::string path;
        std::optional<std::string> was, will; // nothing: no such file
        bool was_link = false, link = false;
        mode_t old_mode = 0644, mode = 0644;
        bool secret = false, keep = false; // keep: what is there now is not ours, it comes back when the description lets go
        bool back = false;                 // it comes back now
        bool differs() const { return was != will || (will && (was_link != link || (!link && old_mode != mode))); }
    };
    std::vector<File> files;
    std::vector<std::vector<std::string>> commands; // for users, before the files
    std::vector<std::string> notes, missing;        // missing: what the description needs and is not here
    std::string record;                             // what is in our hands afterwards
    bool locales = false, menu = false, kernel = false;
    bool any() const;
};
// `root`: another place than /, for the tests.
HostPlan plan_host(const Host& h, const std::string& root = "");
void show_host(const HostPlan& p, bool installing); // installing: what is missing may still come with a package
void carry_out(const HostPlan& p, const std::string& root = ""); // all of it or nothing, except for users
Host host_now(const std::string& root = "");
extern const char* const kernel_config_file;
} // namespace rp
