#pragma once
#include "fetch.hpp"
#include "merge.hpp"

namespace rp {
// Binary packages: the ones in PKGDIR and the ones a binhost offers.
class BinStore {
public:
    explicit BinStore(const Context& c);
    void load_local();
    // Reads the index of every configured binhost. `install`: packages are to be installed, so the keys have to be here.
    void load_remote(Fetcher& f, bool install = false);
    // Sets p.binary to a package that gives the same result as building the ebuild would.
    void find_for(Pkg& p, const Installed& inst, Tree& tree, bool respect_use = true) const;
    // Everything there is of a name, described by the packages themselves.
    std::vector<Pkg> all_of(sv cp) const;
    // Packs image and build-info of a finished build. Returns the file.
    // `into`: one more copy in that directory, which does not count as one of PKGDIR.
    std::string create(Job& j, const std::string& into = {});
    // Unpacks a package into image and build-info of the job.
    void unpack(const std::string& file, Job& j) const;
    // Makes sure a package found on a binhost is here; returns the local file.
    std::string bring(const std::string& where, Fetcher& f, const std::string& log = {});
    std::vector<std::string> warnings;
    size_t count() const { return n_; }
    // Packs an installed package.
    // Configuration files stay out, unless all are wanted or they are as the package brought them.
    std::string quickpkg(Pkg& p, bool with_config, const std::string& root = {}, bool with_unmodified = false);
    bool holds(const std::string& cpv, const std::string& build_time) const;
    // Of several builds of one version the one with these flags comes first: by cpv, "flag" is on and "-flag" is off.
    static std::map<std::string, std::vector<std::string>> preferred;
    void get_keys() const; // has PORTAGE_TRUST_HELPER prepare the keys binary packages are signed with

private:
    struct Item {
        std::map<std::string, std::string> data;
        std::string where; // file or URL
        int priority = 0;
        bool strict = false; // verify-signature of the binhost that listed it
    };
    const Context& ctx_;
    std::string dir_;
    std::map<std::string, std::vector<Item>> items_; // by cpv
    size_t n_ = 0;
    mutable std::map<std::string, Dep> deps_; // by text; stays as long as the store
    std::string signed_manifest(const std::string& file, const std::string& dir, const std::string& who) const;
    const Dep& dep_of(sv text) const;
    mutable std::mutex lock_;
    void read_index(const std::string& text, const std::string& base, int priority, bool strict = false);
    using Listed = std::map<std::string, std::string>; // what the list says about one file
    void index(const std::vector<Listed>& add);
    std::vector<Listed> strays(const std::string& list);
};
} // namespace rp
