#pragma once
#include "exheres.hpp"
#include "pkg.hpp"

#include <map>

namespace rp {
struct Repo {
    std::string name;
    std::string section;  // its name in repos.conf, nearly always the same
    std::string path;     // on this host, root prefix included
    std::string sys_path; // as the target system sees it
    std::vector<int> masters;
    bool has_cache = false;
    int priority = 0;
    bool exheres = false; // its recipes are Exherbo's
    bool cross = false;   // and install below /usr/<target>, as they do at home
    exheres::Target target; // how to translate them
    std::map<std::string, std::string> opts;   // repos.conf
    std::map<std::string, std::string> layout; // metadata/layout.conf
    std::string layout_value(const std::string& k, const std::string& other = {}) const {
        auto it = layout.find(k);
        return it == layout.end() ? other : it->second;
    }
};

// Lines "atom token token..." looked up by package name.
struct AtomTable {
    struct Row {
        Atom atom;
        std::vector<std::string> tokens;
    };
    std::vector<Row> rows;
    StrMap<std::vector<uint32_t>> by_cp;
    std::vector<uint32_t> wild;

    void add(Atom a, std::vector<std::string> tokens);
    // Rows that match, least specific first.
    std::vector<const Row*> match(const Pkg& p, sv repo_name) const;
    bool empty() const { return rows.empty(); }
};

// One layer of USE settings, reduced to "which value does this flag end up with".
struct UseLayer {
    StrMap<bool> flags;
    std::vector<std::pair<std::string, bool>> prefixes; // later ones win
    bool cleared = false;                               // had -*
    void apply(sv token);
    std::optional<bool> get(sv flag) const;
};

using Vars = StrMap<std::string>;
void parse_shell_vars(sv text, Vars& env, Vars& out, const std::string& root = {}, bool expand = true);

class Config {
public:
    explicit Config(std::string root);
    // On a new system the main repository, and the profile in it, are still to be fetched. True: that is no error.
    static bool may_lack_repository;

    std::string root;      // the system packages are installed in; empty: /
    std::string conf_root; // the one whose /etc/portage counts, nearly always the same
    std::vector<Repo> repos;
    std::map<std::string, std::string> repo_defaults; // [DEFAULT] of repos.conf
    std::vector<Repo> absent; // configured, but there is no directory (yet)
    int main_repo = -1;
    std::vector<Atom> system_set;
    std::vector<std::string> provided; // cpvs from package.provided
    std::vector<std::string> warnings;
    std::string arch;
    std::vector<std::string> use_expand, use_expand_hidden;

    int repo_index(sv name) const;
    sv repo_name(const Pkg& p) const { return p.repo < 0 ? sv{} : sv(repos[p.repo].name); }
    // Fills p.flags for an ebuild from the profile and /etc/portage.
    void compute_flags(Pkg& p) const;
    // Which setting decided about a flag of an ebuild: "/etc/portage/package.use", "the default of the ebuild", ...
    std::string flag_reason(const Pkg& p, sv flag) const;
    // Value of a flag outside IUSE that profiles make valid everywhere.
    std::optional<bool> implicit_flag(sv flag) const;
    std::string global_use() const; // what is on for every package, without USE_EXPAND
    const StrSet& implicit_flags() const { return implicit_; }
    bool is_visible(Pkg& p) const;
    // What package.accept_keywords and package.license would have to say.
    std::string keyword_hint(const Pkg& p) const;
    std::vector<std::string> missing_licenses(Pkg& p) const;
    // MaskPackage, MaskUnstable, MaskMissing: as if /etc/portage made no exceptions for single packages.
    uint8_t strict_mask(const Pkg& p) const;
    // The remark above the entry in package.mask, after the name of the file.
    std::vector<std::string> mask_remark(const Pkg& p) const;

    // Every variable with its final value; incremental ones are stacked already.
    Vars vars;
    std::string get(sv name, sv other = {}) const;
    // The settings for one package, /etc/portage/package.env applied.
    Vars package_vars(const Pkg& p) const;
    // What package.use says about a package, in the order it was written.
    std::vector<std::string> package_use(const Pkg& p) const;
    std::vector<std::string> bashrcs(const Pkg& p) const;
    // Directories that hold eclasses for a repository, the one that wins first.
    std::vector<std::string> eclass_dirs(int repo) const;
    std::string ebuild_path(const Pkg& p) const;
    // Directories with exlibs for a recipe; here the last one wins.
    std::vector<std::string> exlib_dirs(int repo, const std::string& recipe) const;
    // Repositories of another distribution fill gaps. What the main ones have as well is only taken from there on request.
    bool is_foreign(const Pkg& p) const;
    void want_foreign(sv cp, sv repo) { foreign_wanted_.emplace(std::string(cp) + "::" + std::string(repo)); }
    std::string host(sv sys) const;
    std::string conf(sv sys) const { return conf_root + std::string(sys); }
    // Non-comment lines of a file, or of every file below a directory.
    std::vector<std::string> lines(const std::string& path) const;
    static bool is_incremental(sv name);
    // Texts that count instead of the files with these names; "alm system" plans with them before it writes anything.
    static std::map<std::string, std::string> pretended;
    static const std::string no_file; // as such a text: there is no such file
    static std::optional<std::string> text_of(const std::string& path);
    // What is in a directory, with the pretended files; nothing when it is no directory.
    static std::optional<std::vector<std::string>> names_in(const std::string& path);

private:
    struct Node {
        std::string path;
        int repo = -1;
        bool user = false;
    };
    struct UseRules { // use.mask or use.force with its package and stable forms
        struct Level {
            UseLayer all, stable;
            AtomTable pkg, pkg_stable;
        };
        std::vector<Level> levels; // profile nodes, lowest first
        std::vector<Level> repo_levels;
    };
    void renew(Vars& to) const;
    std::string profile_env_;
    Vars env_d_, above_;
    std::vector<Node> nodes_;
    std::vector<UseLayer> node_use_;
    std::vector<AtomTable> node_pkg_use_;
    UseLayer conf_use_;
    AtomTable user_pkg_use_;
    UseRules mask_, force_;
    AtomTable repo_mask_; // every repository's own masks, each tied to a repository
    AtomTable profile_mask_, user_mask_, unmask_;
    AtomTable accept_kw_, pkg_license_;
    std::vector<std::string> accept_keywords_;
    std::vector<std::string> accept_license_;
    StrMap<std::vector<std::string>> license_groups_;
    StrSet implicit_;
    mutable StrMap<std::optional<bool>> implicit_cache_;

    UseLayer env_use_;
    std::vector<UseLayer> repo_use_;
    std::vector<AtomTable> repo_pkg_use_;
    AtomTable pkg_env_;
    mutable StrMap<std::pair<Vars, UseLayer>> env_files_;
    const std::pair<Vars, UseLayer>& env_file(const std::string& name) const;
    StrSet foreign_wanted_;
    void load_exheres();
    void load_repos();
    void load_profile();
    void add_node(const std::string& path, int repo, bool user, int depth);
    void load_table(const std::string& path, AtomTable& t, bool use_expand_syntax = false);
    void load_masks(const std::string& path, std::vector<std::string>& stack);
    void load_rules(const std::string& dir, UseRules::Level& m, UseRules::Level& f);
    std::optional<bool> rule(const UseRules& r, const Pkg& p, sv flag, bool stable) const;
    std::vector<std::string> keywords_for(const Pkg& p) const;
    bool is_stable(const Pkg& p) const;
    bool license_ok(Pkg& p, std::vector<std::string>* missing = nullptr) const;
    StrSet expand_licenses(const std::vector<std::string>& tokens) const;
};
bool keyword_match(sv keywords, const std::vector<std::string>& accept, bool force_unstable = false);
} // namespace rp
