#pragma once
#include "build.hpp"

#include <functional>

#include <deque>
#include <map>
#include <set>

namespace rp {
struct Entry {
    enum Type : char { Dir, Obj, Sym, Fif, Dev } type = Dir;
    std::string md5;    // Obj
    std::string target; // Sym
    int64_t mtime = 0;
};
using Contents = std::map<std::string, Entry>;
Contents read_contents(const std::string& file);
std::string format_contents(const Contents& c);

// "Is this path one of them?", also when it is reached through a symlinked directory.
class Owner {
public:
    Owner(const Contents& c, const std::string& root) : c_(&c), root_(root) {}
    const std::pair<const std::string, Entry>* find(const std::string& path) const;

private:
    const Contents* c_;
    std::string root_;
    mutable StrMap<std::vector<const std::string*>> names_;
    mutable bool ready_ = false;
};

// CONFIG_PROTECT.
class Protect {
public:
    Protect(const std::string& root, sv dirs, sv masked);
    bool covers(const std::string& path) const; // path with the root in front

private:
    struct Dir {
        std::string path;
        bool is_dir;
    };
    std::vector<Dir> on_, off_;
};
// The ._cfgNNNN_ name for a file; an older proposal with the same content is used again.
std::string proposal_name(const std::string& dest, const std::string& md5, const std::string& link, bool force);

// Which ELF files need which libraries, for everything installed.
class LinkMap {
public:
    struct Obj {
        std::vector<std::string> paths;
        std::string soname, category;
        std::vector<std::string> needed, rpath;
        std::vector<std::pair<dev_t, ino_t>> dirs; // where it looks for libraries
    };
    LinkMap(const Config& c, const Installed& inst, const std::string& first_needed, const std::vector<std::string>& extra_files);
    const Obj* object(const std::string& path) const;
    using Not = std::function<bool(const std::string&)>;
    // Everything that uses this library, unless something outside `ignore` provides it as well.
    std::vector<const Obj*> consumers(const std::string& path, const Not& ignore) const;
    std::vector<const Obj*> providers(const Obj& consumer, const std::string& soname) const;

private:
    void add(const std::string& path, const std::string& category, const std::string& soname, const std::string& rpath, const std::string& needed);
    std::pair<dev_t, ino_t> key(const std::string& path) const;
    std::string root_;
    std::map<std::pair<dev_t, ino_t>, Obj> objs_;
    std::map<std::pair<std::string, std::string>, std::pair<std::vector<const Obj*>, std::vector<const Obj*>>> by_soname_;
    std::vector<std::pair<dev_t, ino_t>> default_dirs_;
};

struct PreservedLibs {
    struct Rec {
        std::string cpv, counter;
        std::vector<std::string> paths;
    };
    std::map<std::string, Rec> recs; // by cp:slot
    explicit PreservedLibs(const Config& c);
    void save() const;
    std::string file;
};

class Merger {
public:
    Merger(const Context& c, Installed& i) : Merger(c, i, c.cfg) {}
    Merger(const Context& c, Installed& i, const Config& where) : ctx_(c), cfg_(where), inst_(i) {}
    // Puts the image of a job into the system and takes the old version out.
    // `leaving`: blocked packages that will be removed afterwards; they may share files with this one.
    bool merge(Job& j, const std::vector<Pkg*>& leaving = {});
    bool postinst_ok = true; // of the last merge; the package is installed either way
    bool unmerge(Pkg& p);
    void env_update(bool libraries);
    // Files of installed packages, by path.
    std::vector<std::pair<Pkg*, std::string>> owners(const std::vector<std::string>& paths) const;
    std::function<void(const std::string&)> say = [](const std::string& s) { std::fprintf(stderr, "%s\n", s.c_str()); };
    std::function<void(const std::string&, const std::vector<Message>&)> tell; // gets what a package had to say
    int proposals = 0; // configuration files waiting for dispatch-conf

private:
    struct Next { // the package that replaces the one being removed
        const Contents* contents;
        std::string version;
    };
    bool remove(Pkg& p, const Next* next);
    void remove_files(const Contents& files, const std::vector<const Owner*>& owned, Job& j);
    void mask_image(Job& j);
    bool collisions(Job& j, const std::vector<Pkg*>& mine);
    Contents copy(Job& j, Pkg* old);
    std::set<std::string> to_preserve(const Contents& old, const Contents* now, const std::string& needed);
    void prune_preserved();
    std::string next_counter();
    void drop_from_contents(Pkg& p, const std::set<std::string>& paths);

    const Context& ctx_;
    const Config& cfg_;
    Installed& inst_;
};
// Settings as `read` words of env.d and friends.
std::map<std::string, std::string> read_env_d(const Config& c);
} // namespace rp
