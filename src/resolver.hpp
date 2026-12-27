#pragma once
#include "repo.hpp"

#include <functional>
#include <unordered_set>

namespace rp {
struct Options {
    bool update = false, deep = false, newuse = false, changed_use = false;
    bool noreplace = false, with_bdeps = true, dynamic_deps = true;
    bool emptytree = false;    // build everything again
    bool usepkg = false, usepkgonly = false;
    bool newrepo = false, changed_deps = false, changed_slot = false; // more reasons to build again
    // Which changes to /etc/portage may be assumed; the plan then says what they are.
    bool allow_use = true, allow_license = false, allow_keywords = false, allow_masks = false;
    bool elsewhere = false;      // build dependencies belong to another system than what is merged
    bool no_old_depend = false;  // --root-deps=rdeps: leave out DEPEND before EAPI 7
    int tries = 200;   // passes before giving up
    int backtrack = -1; // packages that may be given up on, -1: any number
    bool installed_only = false; // no ebuild counts: the graph is what is needed of the installed system
    std::vector<Atom> exclude; // never build these
    std::function<bool(const Pkg&)> refuse; // as if there were no such ebuild
    // Fills Pkg::binary when a fitting binary package exists.
    std::function<void(Pkg&)> find_binary;
};
struct Merge {
    Pkg* pkg = nullptr;
    Pkg* old = nullptr;      // the installed version in the same slot
    bool new_slot = false;   // other slots are installed
    bool host = false;       // a tool for building, goes into / and not into ROOT
    bool rebuild = false;    // only because a := dependency changed
    std::vector<std::string> why;
    std::vector<int> parents;        // merges that asked for it
    std::vector<int> needs;          // merges that have to be finished first
    std::vector<Pkg*> uninstall;     // blocked packages that nothing needs any more
};
// A line the user has to add to a file below /etc/portage.
struct ConfigChange {
    std::string file, line;
    std::vector<std::string> remarks;
};
struct Result {
    std::vector<Merge> merges;          // in merge order
    std::vector<std::string> errors;    // the plan is not valid while there are any
    std::vector<ConfigChange> changes;
    std::vector<std::string> skipped;   // updates held back
    std::vector<std::string> blocks;
    std::vector<std::string> remarks;   // the plan is valid, but one should know
    std::vector<Pkg*> kept;             // installed packages that stay and are part of the graph
    int passes = 0;
    size_t graph = 0;
};

class Resolver {
public:
    Resolver(const Config& c, Tree& t, const Installed& i, Options o) : cfg_(c), tree_(t), inst_(i), opt_(o) {}
    // `world` is what must keep working: installed packages it reaches are not broken.
    Result solve(const std::vector<Atom>& args, const std::vector<Atom>& sets, const std::vector<Atom>& world,
                 const std::vector<Pkg*>& builders = {}); // builders: what these need to be built and installed is wanted, not they themselves

private:
    struct Req {
        const Atom* atom;
        Pkg* parent;           // null for arguments and sets
        bool optional = false; // build dependency of a package already installed
    };
    struct Sel {
        Pkg* pkg;
        std::vector<Req> reqs;
    };
    struct Choice { // an any-of group waiting for the plain dependencies
        Pkg* parent;
        const Dep* dep;
        uint32_t node;
        DepClass cls;
        bool optional;
    };
    struct Edge {
        Pkg* child;
        DepClass cls;
        const Atom* atom;
    };

    const Config& cfg_;
    Tree& tree_;
    const Installed& inst_;
    Options opt_;
    Result res_;

    // Facts kept between passes; each one makes the next pass avoid a dead end.
    StrMap<std::vector<Req>> learned_;
    std::unordered_set<Pkg*> masked_;
    StrMap<Pkg*> rebuild_; // by slot, the installed package
    std::map<std::pair<Pkg*, std::string>, bool> forced_use_;
    std::unordered_map<Pkg*, bool> can_rebuild_;
    std::deque<Atom> pulled_; // learned_ points into it
    std::unordered_map<Pkg*, std::string> why_masked_;
    bool dirty_ = false;
    std::unordered_set<Pkg*> renewed_; // look_again in this pass

    // State of one pass.
    StrMap<Sel> sel_;
    std::unordered_map<sv, std::vector<Sel*>> sel_cp_;
    std::vector<std::pair<Req, DepClass>> todo_;
    std::vector<Choice> choices_;
    std::vector<Req> blockers_;
    std::unordered_map<Pkg*, std::vector<Edge>> edges_;
    const std::vector<Atom>* world_ = nullptr;
    std::vector<Pkg*> builders_;
    bool here(DepClass c) const { return !opt_.elsewhere || c == RDEPEND || c == PDEPEND; }

    void pass(const std::vector<Atom>& args, const std::vector<Atom>& sets);
    void walk(Pkg* parent, const Dep& d, uint32_t node, DepClass c, bool optional);
    void need(const Req& r, DepClass c);
    void take(const Req& r, DepClass c);
    void decide(const Choice& c);
    void add(Pkg* p, const Req& r, DepClass c);
    void push_deps(Pkg* p);
    const Dep& deps(Pkg& p, DepClass c);
    Pkg* choose(const Req& r);
    bool keep_installed(const Pkg& inst, const Pkg& ebuild) const;
    bool may_rebuild(const Atom& a, Pkg* parent);
    Pkg* best_ebuild(const Atom& a, Pkg* parent, bool with_use, bool with_learned = true);
    Pkg* join(sv cp, sv slot, const std::vector<Req>& reqs);
    bool use_differs(Pkg& old, Pkg& now) const;
    bool built_again(Pkg& old, Pkg& now) const; // for any of the reasons in the options
    std::string plain_deps(const Pkg& flags, sv text) const;
    bool try_use_change(const Req& r);
    bool try_unmask(const Req& r);
    std::unordered_map<Pkg*, int> unmasked_;
    void list_changes();
    // The way from a package up to what was asked for.
    std::vector<std::string> chain(Pkg* p) const;
    std::string trail(Pkg* p) const;
    void look_again(Pkg* p);
    bool drop_binary(const std::vector<Req>& reqs);
    bool drop_rival(const Req& r);
    bool drop_parent(const std::vector<Req>& reqs, const std::string& why);
    bool has_alternative(Pkg* p);
    void check_reverse();
    bool drop_stale();
    void check_blockers();
    bool still_needed(Pkg* p);
    bool excluded(const Pkg& p) const;
    bool has_binary(Pkg& p);
    bool usable_ebuild(Pkg& p);
    std::vector<std::pair<Pkg*, Pkg*>> uninstalls_; // blocker, blocked
    void check_required_use(Pkg* p);
    std::unordered_set<Pkg*> required_installed();
    Pkg* final_match(const Atom& a, Pkg* parent, bool old_state);
    bool satisfied(const Dep& d, uint32_t n, Pkg* parent, bool old_state);
    void order();
    std::string who(const Req& r) const;
    std::string unmet(const Req& r);
};

// Does the package satisfy the atom, given the USE flags of the package that asks?
bool matches(const Config& c, const Pkg& p, const Atom& a, const Pkg* parent, bool with_use, bool ignore_subslot = false);
// What a [use] condition asks for once the parent is known; nothing: it does not matter.
std::optional<bool> wanted(const Config& c, const UseDep& u, const Pkg* parent);
bool flag_on(const Config& c, const Pkg& p, sv flag);
// The plan for everything that is wanted, from the world file and the sets as Config::text_of has them.
Result solve_world(const Config& c, Tree& t, const Installed& i, const Options& o);
} // namespace rp
