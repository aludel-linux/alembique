#pragma once
#include "config.hpp"

#include <deque>
#include <functional>
#include <shared_mutex>

namespace rp {
// Returns one shared copy of the string; it lives as long as the program.
sv intern(sv s);

// Ebuilds of every repository, read on demand from the metadata cache.
class Tree {
public:
    explicit Tree(const Config& c) : cfg_(c) {}
    // Every version of a package, highest first; an overlay goes before the main tree.
    const std::vector<Pkg*>& versions(sv cp);
    const std::vector<Pkg*>& ebuilds(sv cp);
    // With this, binary packages are all there is: it gives the ones of a name, highest first.
    std::function<std::vector<Pkg>(sv cp)> binaries;
    // Package names with this name in any category.
    std::vector<std::string> find_name(sv pn);

    // Every package of a category, and every category.
    std::vector<std::string> names(sv cat);
    std::vector<std::string> categories() const;

    // Makes the metadata of an ebuild that no cache knows; without it such ebuilds are left out.
    std::function<std::optional<std::string>(const std::string& ebuild, int repo)> generate;
    std::vector<std::string> no_metadata; // ebuilds that have no usable cache entry
    size_t loaded = 0;

private:
    struct Ref {
        std::string ver, file;
        int repo;
        std::string recipe = {};
    };
    const Config& cfg_;
    std::deque<Pkg> pool_;
    std::map<int, StrMap<std::vector<std::pair<std::string, std::string>>>> recipes_;
    const StrMap<std::vector<std::pair<std::string, std::string>>>& recipes(int repo);
    StrMap<std::vector<Pkg*>> by_cp_, bin_cp_;
    StrMap<StrMap<std::vector<Ref>>> cats_;
    StrMap<std::vector<Ref>>& category(sv cat);
};

class Installed {
public:
    explicit Installed(const Config& c);
    const std::vector<Pkg*>& versions(sv cp) const;
    Pkg* in_slot(sv cp, sv slot) const;
    Pkg* find(sv cp, sv ver) const;
    // Follow what was merged and unmerged; packages that are gone stay valid as objects.
    Pkg* add(const Config& c, const std::string& cat, const std::string& pf);
    void remove(Pkg* p);
    void refresh(const Config& c); // another program may have been at work
    std::vector<Pkg*> all;
    mutable std::shared_mutex lock; // builds read while a merge writes

private:
    std::deque<Pkg> pool_;
    StrMap<std::vector<Pkg*>> by_cp_;
};

// dirs: where eclasses are looked for when the entry does not say it itself (caches shipped with a repository).
bool cache_fresh(sv text, const std::string& ebuild, const std::string& root, const std::vector<std::string>& dirs = {});
void read_installed(Pkg& p, const Config& c);

const Dep& deps_of(Pkg& p, DepClass c);
} // namespace rp
