#pragma once
#include "util.hpp"

#include <map>
#include <sys/types.h>

namespace rp {
// The history of /etc in a git repository of its own, one commit for every state of the system that left something different
// behind. It lies outside /etc, so it does not get in the way of etckeeper. Only plumbing is used: neither filters nor hooks
// nor ignore files that lie in /etc have a say.
class Etc {
public:
    struct File {
        std::string text; // of a link: where it points
        std::string owner; // user:group
        mode_t mode = 0644;
        bool link = false;
        bool operator==(const File&) const = default;
    };
    struct Tree {
        std::map<std::string, File> files;         // by path, "/etc/..."
        std::map<std::string, std::string> closed; // only root may read them: time and size instead of what they hold
    };
    struct Change {
        std::string path;
        std::optional<File> was, will;
    };
    // `root`: another place than /, for the tests.
    explicit Etc(std::string root = "");
    Tree now() const;
    std::optional<Tree> then(int state) const; // nothing: there is no copy of it
    std::optional<Tree> entry(const std::string& id) const; // one of those the log names
    // Keeps /etc as it is now for this state; what the state had before stays in the history. False: nothing was new.
    bool save(int state, const std::string& why) const;
    std::vector<std::string> log() const;

    // What has to change for `now` to become `then`. Files that make themselves, and accounts, are not in it.
    static std::vector<Change> differences(const Tree& now, const Tree& then);
    // Members of groups that people (not the accounts of services) were or were not then: commands, and what is only said.
    static std::vector<std::vector<std::string>> memberships(const Tree& now, const Tree& then, std::vector<std::string>& notes);
    static void show(const std::vector<Change>& v, bool contents);
    void put_back(const std::vector<Change>& v) const;

private:
    std::string root_, store_;
    std::optional<Tree> read(const std::string& ref) const;
};
} // namespace rp
