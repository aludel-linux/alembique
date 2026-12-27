// The package manager itself: options, the plan, and carrying it out.
#include "base.hpp"
#include "binpkg.hpp"
#include "commands.hpp"
#include "declare.hpp"
#include "extras.hpp"
#include "kernels.hpp"
#include "elog.hpp"
#include "hash.hpp"
#include "resolver.hpp"
#include "sync.hpp"
#include "upkeep.hpp"
#include "version.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <regex>
#include <termios.h>
#include <thread>
#include <unistd.h>

namespace rp {
namespace {
const char* const usage = R"(alm [options] <atom | name | file | @world | @system | @set>...
alm --unmerge|--depclean|--prune|--search|--config|--info|--sync|--regen|--quickpkg [arguments]
alm news | dispatch-conf | portageq | ebuild | webrsync [arguments]
alm why ATOM            where it came from, what holds it, who set its flags
alm try ATOM            install it into a layer that is forgotten afterwards; "alm try --help"
alm snapshots           the system as it was before each change (btrfs, ZFS); "alm snapshots --help"

What to do
  -p, --pretend         only show the plan          -a, --ask            show it and ask
  -C, --unmerge         remove, whatever needs it   -c, --depclean       remove what nothing needs
  -P, --prune           remove old slots            -s, --search TEXT    names; -S also descriptions
      --sync [REPO]     update the repositories         --config ATOM    run pkg_config
      --info [ATOM]     settings for bug reports        --regen          make missing metadata
      --quickpkg ATOM   pack what is installed          --list-sets      names of sets
      --include-config y, --include-unmodified-config y  with --quickpkg: files below /etc as well
      --deselect ATOM   take out of the world file      --resume         go on with the last list
      --check-news      count unread news items         news             list and read them
      --fixpackages     apply package moves             --env-update     rebuild /etc/profile.env
Which packages
  -u, --update          newer versions of what was asked for
  -D, --deep            dependencies of installed packages, too
  -N, --newuse          rebuild when IUSE or enabled flags changed
  -U, --changed-use     rebuild only when enabled flags changed
      --newrepo         rebuild when the ebuild now comes from another repository
      --changed-deps    rebuild when the dependencies in the ebuild changed (--changed-slot: the slot)
  -e, --emptytree       everything again            -n, --noreplace      skip what is installed
  -O, --nodeps          no dependencies             -o, --onlydeps       only the dependencies
  -X, --exclude ATOMS   leave these alone               --with-bdeps y|n build dependencies (default y,
                                                 n with -k, -g)
      --dynamic-deps y|n
      --base            the base may change (only with /etc/alembique/base.conf: ports leave it alone otherwise)
      --backtrack N     how many versions may be given up on to find a plan (default: any number)
When something is masked or a USE flag stands in the way
      --autounmask y|n  assume the changes to /etc/portage that make a plan possible, and list them
                        (not given: USE flags only; y: licences, keywords and masks, too)
      --autounmask-use, --autounmask-license, --autounmask-keep-keywords, --autounmask-keep-masks y|n
      --autounmask-write         write them, to be accepted with dispatch-conf
      --autounmask-continue      write them for good and go on
      --autounmask-only          show the changes and nothing else
How
  -1, --oneshot         do not add to the world file
  -j, --jobs [N]        packages at the same time   -l, --load-average N
      --keep-going      continue after a failure        --skipfirst      with --resume
  -f, --fetchonly       only download                -b, --buildpkg       pack everything built
  -B, --buildpkgonly    pack, do not install         -k, --usepkg         use fitting binary packages
  -K, --usepkgonly      nothing but those            -g, --getbinpkg      from a binhost, too (-G: only)
  -v, --verbose         all USE flags                -q, --quiet          less output
      --quiet-build y|n build output only in the log     --color y|n
      --root DIR        install into DIR; the settings come from here, and so do the tools for building
      --root-deps       what is only needed for building goes into DIR, too (=rdeps: leave out old DEPENDs)
      --config-root DIR take /etc/portage from below DIR
      --system DIR      look at another system, settings and all; only together with -p
  -t, --tree            what is needed below what needs it
      --why, --timing
      --recipes         what changed in the ebuilds since they were built here (with --ask: answer d)
      --abi stop|warn|no        a new library lacks what installed programs use: do not install it (default),
                        only say so, do not look
      --pause battery,busy=40   builds wait while the computer runs on its battery, or while others use
                        more than that much of the processor (ALM_PAUSE in make.conf)
      --bars candy|blocks|plain|no      progress in a terminal (ALM_BARS); needs the quiet build it brings along
      --no-snapshot     none this time
)";
std::string use_string(const Config& cfg, const Merge& m, bool verbose) {
    std::map<std::string, std::pair<std::string, std::string>> groups; // variable -> on, off
    for (auto& f : m.pkg->flags) {
        std::string var = "USE";
        sv name = f.name;
        for (auto& e : cfg.use_expand) {
            std::string pre = e + "_";
            for (char& c : pre) c = std::tolower(c);
            if (f.name.starts_with(pre)) var = e, name = f.name.substr(pre.size());
        }
        if (std::find(cfg.use_expand_hidden.begin(), cfg.use_expand_hidden.end(), var) != cfg.use_expand_hidden.end())
            continue;
        std::string mark;
        if (m.old) {
            auto* o = m.old->flag(f.name);
            if (!o) mark = f.on ? "%*" : "%";
            else if (o->on != f.on) mark = "*";
        }
        if (!verbose && m.old && mark.empty()) continue;
        std::string t = (f.on ? "" : "-") + std::string(name) + mark;
        if (f.fixed) t = "(" + t + ")";
        auto& g = groups[var];
        auto& side = f.on ? g.first : g.second;
        side += (side.empty() ? "" : " ") + t;
    }
    std::string r;
    auto put = [&](const std::string& var) {
        auto it = groups.find(var);
        if (it == groups.end()) return;
        auto& [on, off] = it->second;
        r += "  " + var + "=\"" + on + (on.empty() || off.empty() ? "" : " ") + off + "\"";
    };
    put("USE");
    for (auto& [v, g] : groups)
        if (v != "USE") put(v);
    return r;
}

struct Args {
    Options opt;
    std::string root, conf_root, action = "merge", color, root_deps, pack_options;
    bool pretend = false, ask = false, oneshot = false, fetchonly = false, buildpkg = false, buildpkgonly = false, getbinpkg = false, no_getbinpkg = false, base = false, bdeps_given = false, bdeps_auto = true;
    bool nodeps = false, onlydeps = false, keep_going = false, verbose = false, quiet = false, timing = false, why = false, resume = false;
    bool tree = false, unmask_write = false, unmask_continue = false, unmask_only = false;
    std::optional<bool> unmask, unmask_use, unmask_license, keep_keywords, keep_masks;
    bool skipfirst = false, noconfmem = false, descriptions = false, select = true;
    std::optional<bool> quiet_build;
    bool recipes = false, no_snapshot = false;
    std::string abi, pause, bars;
    bool pause_given = false;
    int jobs = 1;
    double load = 0;
    std::vector<std::string> names;
};

void parse(const std::vector<std::string>& v, Args& a, bool only_pretend) {
    static const std::map<char, std::string> letters{
        {'p', "--pretend"}, {'a', "--ask"}, {'C', "--unmerge"}, {'c', "--depclean"}, {'P', "--prune"}, {'s', "--search"}, {'S', "--searchdesc"},
        {'u', "--update"}, {'D', "--deep"}, {'N', "--newuse"}, {'U', "--changed-use"}, {'e', "--emptytree"}, {'n', "--noreplace"}, {'O', "--nodeps"},
        {'o', "--onlydeps"}, {'X', "--exclude"}, {'1', "--oneshot"}, {'j', "--jobs"}, {'l', "--load-average"}, {'f', "--fetchonly"}, {'b', "--buildpkg"},
        {'B', "--buildpkgonly"}, {'k', "--usepkg"}, {'K', "--usepkgonly"}, {'g', "--getbinpkg"}, {'G', "--getbinpkgonly"}, {'v', "--verbose"},
        {'q', "--quiet"}, {'t', "--tree"}, {'r', "--resume"}, {'h', "--help"}, {'V', "--version"}, {'W', "--deselect"}, {'w', "--select"}};
    std::vector<std::string> w;
    for (size_t i = 0; i < v.size(); ++i) { // -puDN and -j4 to long options
        auto& x = v[i];
        if (x.size() < 2 || x[0] != '-' || x[1] == '-') {
            w.push_back(x);
            continue;
        }
        for (size_t k = 1; k < x.size(); ++k) {
            auto it = letters.find(x[k]);
            if (it == letters.end()) fail(std::string("unknown option -") + x[k]);
            std::string o = it->second;
            if ((x[k] == 'j' || x[k] == 'l' || x[k] == 'X') && k + 1 < x.size() && (x[k] == 'X' || std::isdigit(static_cast<unsigned char>(x[k + 1])))) {
                o += "=" + x.substr(k + 1);
                k = x.size();
            }
            w.push_back(o);
        }
    }
    for (size_t i = 0; i < w.size(); ++i) {
        std::string o = w[i], val;
        bool has = false;
        if (!o.starts_with("--")) {
            a.names.push_back(o);
            continue;
        }
        if (size_t e = o.find('='); e != std::string::npos) val = o.substr(e + 1), o.resize(e), has = true;
        auto next = [&] {
            if (has) return val;
            if (i + 1 >= w.size()) fail(o + " needs a value");
            return w[++i];
        };
        auto yes = [&] { // an optional y or n
            if (!has && i + 1 < w.size() && (w[i + 1] == "y" || w[i + 1] == "n" || w[i + 1] == "True" || w[i + 1] == "False")) val = w[++i];
            return val != "n" && val != "False";
        };
        auto number = [&](double other) {
            if (!has && i + 1 < w.size() && !w[i + 1].empty() && w[i + 1].find_first_not_of("0123456789.") == std::string::npos) val = w[++i];
            return val.empty() ? other : std::atof(val.c_str());
        };
        if (o == "--pretend") a.pretend = yes();
        else if (o == "--ask") a.ask = yes();
        else if (o == "--root") a.root = next();
        else if (o == "--config-root") a.conf_root = next();
        else if (o == "--system") a.root = a.conf_root = next();
        else if (o == "--root-deps") {
            if (!has && i + 1 < w.size() && w[i + 1] == "rdeps") val = w[++i];
            a.root_deps = val == "rdeps" ? "rdeps" : "yes";
        }
        else if (o == "--unmerge" || o == "--depclean" || o == "--prune" || o == "--sync" || o == "--config" || o == "--info" || o == "--regen" ||
                 o == "--quickpkg" || o == "--list-sets" || o == "--deselect" || o == "--search" || o == "--fixpackages" || o == "--env-update" ||
                 o == "--check-news" || o == "--help" || o == "--version" || o == "--check-metadata")
            a.action = o.substr(2);
        else if (o == "--metadata") a.action = "regen";
        else if (o == "--searchdesc") a.action = "search", a.descriptions = true;
        else if (o == "--update") a.opt.update = yes();
        else if (o == "--deep") number(0), a.opt.deep = true;
        else if (o == "--newuse") a.opt.newuse = yes();
        else if (o == "--changed-use") a.opt.changed_use = yes();
        else if (o == "--emptytree") a.opt.emptytree = yes();
        else if (o == "--noreplace") a.opt.noreplace = yes();
        else if (o == "--nodeps") a.nodeps = true;
        else if (o == "--onlydeps") a.onlydeps = yes();
        else if (o == "--include-config" || o == "--include-unmodified-config") a.pack_options += " " + std::string(o) + (yes() ? "=y" : "=n");
        else if (o == "--exclude")
            each_word(next(), [&](sv x) {
                auto e = parse_atom(x, true);
                if (!e) e = parse_atom("*/" + std::string(x), true);
                if (!e) fail("--exclude: not a valid atom: " + std::string(x));
                a.opt.exclude.push_back(*e);
            });
        else if (o == "--with-bdeps") a.opt.with_bdeps = next() != "n", a.bdeps_given = true;
        else if (o == "--base") a.base = yes();
        else if (o == "--with-bdeps-auto") a.bdeps_auto = yes();
        else if (o == "--dynamic-deps") a.opt.dynamic_deps = yes();
        else if (o == "--oneshot") a.oneshot = yes();
        else if (o == "--select") a.select = yes();
        else if (o == "--jobs") a.jobs = int(number(std::max(1u, std::thread::hardware_concurrency())));
        else if (o == "--load-average") a.load = number(0);
        else if (o == "--keep-going") a.keep_going = yes();
        else if (o == "--resume") a.resume = true;
        else if (o == "--skipfirst") a.skipfirst = true;
        else if (o == "--fetchonly" || o == "--fetch-all-uri") a.fetchonly = true;
        else if (o == "--buildpkg") a.buildpkg = yes();
        else if (o == "--buildpkgonly") a.buildpkgonly = a.buildpkg = true;
        else if (o == "--usepkg") a.opt.usepkg = yes();
        else if (o == "--usepkgonly") a.opt.usepkgonly = yes(), a.opt.usepkg = a.opt.usepkg || a.opt.usepkgonly;
        else if (o == "--getbinpkg") a.getbinpkg = yes(), a.no_getbinpkg = !a.getbinpkg, a.opt.usepkg = a.opt.usepkg || a.getbinpkg;
        else if (o == "--getbinpkgonly") a.getbinpkg = a.opt.usepkgonly = a.opt.usepkg = true;
        else if (o == "--verbose") a.verbose = yes();
        else if (o == "--quiet") a.quiet = yes();
        else if (o == "--quiet-build") a.quiet_build = yes();
        else if (o == "--color") a.color = next();
        else if (o == "--noconfmem") a.noconfmem = true;
        else if (o == "--timing") a.timing = true;
        else if (o == "--explain") a.action = "explain";
        else if (o == "--recipes") a.recipes = yes();
        else if (o == "--no-snapshot") a.no_snapshot = true;
        else if (o == "--pause") a.pause = next(), a.pause_given = true, Pace::parse(a.pause);
        else if (o == "--bars") a.bars = next(), Screen::style(a.bars);
        else if (o == "--abi") {
            if (a.abi = next(); a.abi != "stop" && a.abi != "warn" && a.abi != "no") fail("--abi: stop, warn or no, not \"" + a.abi + "\"");
        }
        else if (o == "--why") a.why = true;
        else if (o == "--tree") a.tree = yes();
        else if (o == "--newrepo") a.opt.newrepo = yes();
        else if (o == "--changed-deps") a.opt.changed_deps = yes();
        else if (o == "--changed-slot") a.opt.changed_slot = yes();
        else if (o == "--backtrack") a.opt.backtrack = int(number(20));
        else if (o == "--autounmask") a.unmask = yes();
        else if (o == "--autounmask-use") a.unmask_use = yes();
        else if (o == "--autounmask-license") a.unmask_license = yes();
        else if (o == "--autounmask-keep-keywords") a.keep_keywords = yes();
        else if (o == "--autounmask-keep-masks") a.keep_masks = yes();
        else if (o == "--autounmask-write") a.unmask_write = yes();
        else if (o == "--autounmask-continue") a.unmask_continue = yes();
        else if (o == "--autounmask-only") a.unmask_only = yes();
        else if (o == "--changed-deps-report" || o == "--nospinner" || o == "--verbose-conflicts" || o == "--unordered-display" || o == "--alphabetical") yes();
        else if (o == "--complete-graph" || o == "--misspell-suggestions" || o == "--quiet-fail" ||
                 o == "--autounmask-backtrack" || o == "--quiet-unmerge-warn" || o == "--fuzzy-search")
            number(0), yes(); // accepted for the sake of old habits, without effect
        else fail("unknown option " + o);
    }
    // Not asked for at all: only USE changes. With --autounmask: everything that is not kept back.
    bool off = a.unmask && !*a.unmask, on = a.unmask.value_or(false);
    a.opt.allow_use = !off && a.unmask_use.value_or(true);
    a.opt.allow_license = !off && a.unmask_license.value_or(on);
    a.opt.allow_keywords = !off && !a.keep_keywords.value_or(!on);
    a.opt.allow_masks = !off && !a.keep_masks.value_or(!on);
    if (a.unmask_only) a.pretend = true;
    if (only_pretend) {
        if (a.action != "merge" && a.action != "help" && a.action != "version" && a.action != "check-metadata") fail("this program only shows plans");
        a.pretend = true, a.ask = false;
    }
}

struct Sets {
    const Config& cfg;
    std::vector<std::string> files(const std::string& n) const {
        return cfg.lines(n);
    }
    void load(const std::string& n, std::vector<Atom>& out) const {
        auto file = [&](const std::string& path) {
            auto t = Config::text_of(path);
            if (!t) return false;
            each_line(*t, [&](sv l) {
                l = trim(l.substr(0, l.find('#')));
                if (l.empty()) return;
                if (l[0] == '@') load(std::string(l.substr(1)), out);
                else if (auto a = parse_atom(l)) out.push_back(std::move(*a));
            });
            return true;
        };
        if (n == "system" || n == "profile") {
            out.insert(out.end(), cfg.system_set.begin(), cfg.system_set.end());
        } else if (Base b; n == "base" && (b = Base::read(cfg)).on) {
            out.insert(out.end(), b.atoms.begin(), b.atoms.end());
        } else if (n == "selected" || n == "selected-packages" || n == "world") {
            file(cfg.root + "/var/lib/portage/world");
            if (n != "selected-packages") file(cfg.root + "/var/lib/portage/world_sets");
            if (n == "world") {
                Base b = Base::read(cfg);
                load(b.on ? "base" : "system", out);
            }
        } else if (!file(cfg.conf("/etc/portage/sets/") + n)) {
            for (auto& r : cfg.repos)
                if (file(r.path + "/sets/" + n)) return;
            fail("no such set: @" + n);
        }
    }
};

bool confirm(const std::string& q, const std::string& more = {}) { // `more` is shown on "d"
    if (isatty(0)) tcflush(0, TCIFLUSH); // an Enter from before the question is no answer to it
    std::fprintf(stderr, "\n%s [Yes/No%s] ", q.c_str(), more.empty() ? "" : "/d");
    std::string l;
    for (int c; (c = std::getchar()) != EOF && c != '\n';) l += char(std::tolower(c));
    if (l == "d" && !more.empty()) {
        std::fputs(("\n" + more).c_str(), stdout), std::fflush(stdout);
        return confirm(q, more);
    }
    if (l.empty() && std::feof(stdin)) return false;
    return l.empty() || l == "y" || l == "yes";
}

// ---- /var/log/emerge.log, in the words qlop and genlop look for -----------------
class History {
public:
    explicit History(const Config& c) : file_(c.conf("/var/log/emerge.log")) {}
    void operator()(const std::string& s) {
        std::lock_guard g(m_);
        try {
            append_file(file_, std::to_string(std::time(nullptr)) + ": " + s + "\n");
        } catch (const std::exception&) {}
    }

private:
    std::string file_;
    std::mutex m_;
};

struct Session {
    const Args& a;
    Config& cfg;
    Context& ctx;
    Installed& inst;
    Installed& host; // the system that builds; the same one unless there is a ROOT
    Tree& tree;
    Sets sets{cfg};
    Fetcher fetcher{ctx};
    BinStore bins{ctx};
    Merger merger{ctx, inst, cfg}, host_merger{ctx, host};
    Elog elog{ctx, cfg.root}, host_elog{ctx};
    bool apart() const { return &host != &inst; }
    void aim(Job& j, const Merge& m) { // which system it is built for
        j.installed = m.host ? &host : &inst;
        if (apart()) j.tools = &host;
        if (!m.host) j.root = cfg.root;
    }
    History history{cfg};
    SharedCache shared{ctx};
    std::mutex notes_lock;
    std::set<std::string> leaving;      // installed packages that this run replaces later
    std::string abi_notes;              // said again at the end
    struct Lacking {
        std::string of, root;
        Breakage what;
    };
    std::vector<Lacking> lacking; // libraries that were not there when their user came; a later package may have brought them
    std::set<std::string> abi_broken;   // slots of packages to rebuild
    bool may_break(Job& j, const Merge& m, const std::string& of);
    std::string say_changes(const std::vector<Merge>& plan, bool colour) {
        std::string s;
        for (auto& m : plan)
            if (!m.host) s += recipe_changes(cfg, *m.pkg, m.old, colour);
        return s;
    }

    std::string world_file() const { return cfg.host("/var/lib/portage/world"); }
    std::string resume_file() const { return cfg.conf("/var/cache/edb/alm-resume"); }
    void need_root() const {
        if (!ctx.root) fail("only root can do this; -p shows the plan");
        if (!cfg.conf_root.empty()) fail("--system only works together with -p");
        if (apart()) make_dirs(cfg.host("/var/db/pkg"));
        if (!is_dir(cfg.host("/var/db/pkg"))) fail("there is no " + cfg.host("/var/db/pkg") + ": this is not a Gentoo system");
    }

    // An argument as an atom: a name without category, or a file of an installed package.
    Atom resolve_name(const std::string& n, bool installed_only) {
        Atom x = resolve_name_(n, installed_only);
        if (int r = x.repo.empty() ? -1 : cfg.repo_index(x.repo); r >= 0 && cfg.repos[r].exheres) {
            x.cp = cfg.repos[r].target.name(x.cp); // both the name there and the one here will do
            cfg.want_foreign(x.cp, x.repo);
        }
        return x;
    }
    Atom resolve_name_(const std::string& n, bool installed_only) {
        if (n.starts_with("/") || n.starts_with("./")) {
            std::string f = n.starts_with("/") ? n : real_path(n);
            if (f.ends_with(".ebuild")) {
                std::string pf = base_name(f);
                pf.resize(pf.size() - 7);
                if (auto x = parse_atom("=" + base_name(dir_name(dir_name(f))) + "/" + pf)) return *x;
            }
            auto who = merger.owners({f});
            if (who.empty()) fail("no installed package has the file " + n);
            Atom x;
            x.cp = who[0].first->cp, x.slot = who[0].first->slot;
            return x;
        }
        if (auto x = parse_atom(n)) return *x;
        size_t at = n.find_first_not_of("<>=~!");
        auto x = at == std::string::npos ? std::nullopt : parse_atom(n.substr(0, at) + "x/" + n.substr(at));
        if (!x && at == 0) // "pkg-1.2" for something that is there
            x = parse_atom("=x/" + n);
        if (!x) fail("not a valid atom: " + n);
        sv pn = sv(x->cp).substr(2);
        std::vector<std::string> found;
        if (installed_only) {
            for (Pkg* p : inst.all)
                if (p->pn() == pn && std::find(found.begin(), found.end(), p->cp) == found.end()) found.emplace_back(p->cp);
        } else {
            found = tree.find_name(pn);
        }
        if (found.size() > 1) {
            std::vector<std::string> real;
            for (auto& f : found)
                if (!f.starts_with("virtual/") && !f.starts_with("acct-")) real.push_back(f);
            if (real.size() == 1) found = real;
        }
        if (found.empty()) fail("no package called " + n + (installed_only ? " is installed" : ""));
        if (found.size() > 1) fail(n + " is ambiguous: " + join(found));
        x->cp = found[0];
        return *x;
    }

    // ---- the world file --------------------------------------------------------
    void edit_world(const std::function<void(std::set<std::string>&)>& f, const std::string& asked = {}) {
        make_dirs(dir_name(world_file()));
        Lock lock(cfg.host("/var/lib/portage/.world.portage_lockfile"), "the world file");
        std::set<std::string> v;
        if (auto t = read_file(world_file())) each_line(*t, [&](sv l) {
            if (l = trim(l); !l.empty()) v.emplace(l);
        });
        auto was = v;
        f(v);
        if (v != was) {
            std::string s;
            for (auto& x : v) s += x + "\n";
            write_file(world_file(), s, 0644);
        }
        Wanted now;
        for (auto& x : v)
            if (!was.contains(x) || x == asked) now.added.push_back(x);
        for (auto& x : was)
            if (!v.contains(x)) now.removed.push_back(x);
        describe(now, cfg.root);
    }
    std::string world_atom(const Atom& arg, const Pkg& p) {
        std::string s(p.cp);
        std::set<sv> slots;
        for (Pkg* q : tree.versions(p.cp)) slots.insert(q->slot);
        if (!arg.slot.empty() && slots.size() > 1) s += ":" + arg.slot;
        if (!arg.repo.empty()) s += "::" + arg.repo;
        return s;
    }
    std::string inst_world(const std::string& w, const Pkg& p) { // what stands for it there already
        for (auto& l : cfg.lines(world_file()))
            if (l == p.cp) return l;
        return w;
    }
    void remember(const Atom& arg, const Pkg& p) {
        for (auto& x : cfg.system_set)
            if (x.cp == p.cp && arg.slot.empty()) return;
        std::string w = world_atom(arg, p);
        edit_world([&](auto& v) {
            if (v.contains(std::string(p.cp)) || !v.insert(w).second) return;
            std::fprintf(stderr, ">>> Recording %s in \"world\" favorites file...\n", w.c_str());
        }, inst_world(w, p));
    }

    // ---- changes to /etc/portage that a plan needs -------------------------------
    void show_changes(const Result& r) {
        std::string last;
        for (auto& c : r.changes) {
            if (c.file != last) std::printf("\nThis plan needs changes to /etc/portage/%s:\n", c.file.c_str());
            last = c.file;
            for (auto& x : c.remarks) std::printf("%s\n", x.c_str());
            std::printf("%s\n", c.line.c_str());
        }
    }
    // The file that is read last, so that nothing after it undoes the change.
    static std::string last_file(const std::string& p) {
        if (!is_dir(p)) return p;
        auto v = list_dir(p);
        std::sort(v.begin(), v.end());
        for (size_t i = v.size(); i-- > 0;) {
            if (v[i][0] == '.' || v[i].ends_with("~") || v[i] == "CVS") continue;
            std::string f = last_file(p + "/" + v[i]);
            if (!is_dir(f)) return f;
        }
        return p + "/zz-autounmask";
    }
    void write_changes(const Result& r, bool for_good) {
        std::map<std::string, std::string> add;
        for (auto& c : r.changes) {
            for (auto& x : c.remarks) add[c.file] += x + "\n";
            add[c.file] += c.line + "\n";
        }
        for (auto& [f, text] : add) {
            std::string dir = cfg.conf("/etc/portage/"), name = f;
            if (f == "package.accept_keywords" && !exists(dir + f) && exists(dir + "package.keywords")) name = "package.keywords";
            std::string file = last_file(dir + name), now = read_file(file).value_or("");
            if (!now.empty() && now.back() != '\n') now += '\n';
            make_dirs(dir_name(file));
            std::string to = for_good || !Protect(cfg.conf_root, cfg.get("CONFIG_PROTECT"), cfg.get("CONFIG_PROTECT_MASK")).covers(file) ? file : proposal_name(file, digest(now + text, MD5).md5, "", true);
            write_file(to, now + text, 0644);
            std::fprintf(stderr, ">>> Wrote %s\n", to.c_str());
        }
        if (!for_good) std::fputs(" * Accept the changes with dispatch-conf, then try again.\n", stderr);
    }

    // ---- showing a plan ----------------------------------------------------------
    int show(const Result& r, bool verbose) {
        int fresh = 0, up = 0, down = 0, slot = 0, again = 0, binary = 0;
        uint64_t bytes = 0;
        std::vector<std::pair<size_t, int>> lines; // which merge, how far to the right
        if (a.tree) {
            std::vector<std::vector<size_t>> below(r.merges.size());
            for (size_t i = r.merges.size(); i-- > 0;)
                for (int p : r.merges[i].parents) below[p].push_back(i);
            std::vector<bool> seen(r.merges.size());
            std::function<void(size_t, int)> put = [&](size_t i, int depth) {
                if (seen[i]) return;
                seen[i] = true;
                lines.emplace_back(i, depth);
                for (size_t k : below[i]) put(k, depth + 1);
            };
            for (size_t i = r.merges.size(); i-- > 0;)
                if (r.merges[i].parents.empty()) put(i, 0);
            for (size_t i = r.merges.size(); i-- > 0;) put(i, 0); // what only a circle leads to
        } else {
            for (size_t i = 0; i < r.merges.size(); ++i) lines.emplace_back(i, 0);
        }
        for (auto [index, depth] : lines) {
            auto& m = r.merges[index];
            char c[] = "       ";
            int v = m.old ? vercmp(m.pkg->ver, m.old->ver) : 0;
            if (!m.old) {
                c[1] = 'N';
                if (m.new_slot) c[2] = 'S', ++slot;
                else ++fresh;
            } else if (v == 0) {
                if (m.rebuild) c[1] = 'r';
                c[2] = 'R', ++again;
            } else {
                c[4] = 'U';
                if (v < 0) c[5] = 'D', ++down;
                else ++up;
            }
            auto strict = cfg.strict_mask(*m.pkg);
            c[6] = strict & MaskPackage ? '#' : strict & MaskMissing ? '*' : strict & MaskUnstable ? '~' : ' ';
            bool bin = !m.pkg->binary.empty();
            binary += bin;
            std::string line = std::string(bin ? "[binary " : "[ebuild ") + c + "] " + std::string(2 * depth, ' ') + m.pkg->cpv();
            if (m.pkg->slot != "0" || m.pkg->subslot != m.pkg->slot) {
                line += ":" + std::string(m.pkg->slot);
                if (m.pkg->subslot != m.pkg->slot) line += "/" + std::string(m.pkg->subslot);
            }
            line += "::" + std::string(cfg.repo_name(*m.pkg));
            if (m.old && v) line += " [" + m.old->ver + "]";
            if (m.new_slot) {
                std::string others;
                for (auto& o : (m.host ? host : inst).versions(m.pkg->cp)) others = o->ver + (others.empty() ? "" : ", ") + others;
                line += " [" + others + "]";
            }
            if (apart() && !m.host) line += " to " + cfg.root + "/";
            line += use_string(cfg, m, verbose);
            if (verbose && !bin && cfg.conf_root.empty()) {
                uint64_t n = fetcher.missing(Job(ctx, *m.pkg, Job::Source));
                bytes += n;
                line += "  " + std::to_string((n + 1023) / 1024) + " KiB";
            }
            std::puts(line.c_str());
            for (Pkg* u : m.uninstall) std::puts(("[uninstall     ] " + u->cpv() + "  (blocked by " + m.pkg->cpv() + ")").c_str());
            if (a.why)
                for (auto& w : m.why) std::printf("      %s\n", w.c_str());
        }
        std::printf("\nTotal: %zu packages (%d upgrades, %d downgrades, %d new, %d in new slots, %d reinstalls", r.merges.size(), up, down, fresh, slot, again);
        if (binary) std::printf(", %d binaries", binary);
        std::printf(")");
        if (verbose && cfg.conf_root.empty()) std::printf(", Size of downloads: %llu KiB", static_cast<unsigned long long>((bytes + 1023) / 1024));
        std::puts("");
        auto section = [](const char* title, const std::vector<std::string>& v) {
            if (v.empty()) return;
            std::printf("\n%s\n", title);
            for (auto& s : v) std::printf("  %s\n", s.c_str());
        };
        section("Held back:", r.skipped);
        section("Blockers:", r.blocks);
        show_changes(r);
        section("Remarks:", r.remarks);
        section("Errors, the plan is not valid:", r.errors);
        section("Ebuilds without metadata, ignored:", tree.no_metadata);
        section("Configuration warnings:", cfg.warnings);
        section("Binary packages:", bins.warnings);
        std::fflush(stdout);
        // Like emerge: 1 when the plan cannot be carried out as things stand.
        return r.errors.empty() && r.changes.empty() && r.blocks.empty() ? 0 : 1;
    }

    // The := dependencies of what is going to be compiled, as they will be in ROOT.
    std::vector<Atom> libraries_there(const Result& r) {
        std::vector<Atom> out;
        std::set<std::string> seen;
        for (auto& m : r.merges) {
            if (!m.pkg->binary.empty()) continue;
            Dep d = parse_dep(m.pkg->dep_text[DEPEND]);
            std::function<void(uint32_t)> look = [&](uint32_t g) {
                children(d, g, [&](uint32_t k) {
                    auto& n = d.nodes[k];
                    if (n.kind != DepNode::Leaf) {
                        if ((n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) || flag_on(cfg, *m.pkg, n.text) == (n.kind == DepNode::IfUse)) look(k);
                        return;
                    }
                    auto& a = d.atoms[n.atom];
                    if (a.blocker || a.slot_op != '=') return;
                    const Pkg* best = nullptr;
                    auto consider = [&](const Pkg* p) {
                        if (p->cp == a.cp && matches(cfg, *p, a, m.pkg, false) && (!best || vercmp(p->ver, best->ver) > 0)) best = p;
                    };
                    for (auto& x : r.merges) consider(x.pkg);
                    for (Pkg* p : inst.versions(a.cp)) // unless something else takes its slot
                        if (std::none_of(r.merges.begin(), r.merges.end(), [&](auto& x) { return x.pkg->cp == p->cp && x.pkg->slot == p->slot; })) consider(p);
                    if (!best) return;
                    Atom s;
                    s.cp = best->cp, s.slot = best->slot, s.subslot = best->subslot;
                    if (seen.insert(s.str()).second) out.push_back(s);
                });
            };
            if (d.ok) look(0);
        }
        return out;
    }

    // What the merges into ROOT need for building goes into / before them.
    void add_tools(Result& r) {
        std::vector<Pkg*> builders;
        for (auto& m : r.merges) builders.push_back(m.pkg);
        std::vector<Atom> world;
        Sets{ctx.cfg}.load("world", world);
        Options o = a.opt;
        o.elsewhere = false;
        if (a.opt.find_binary) o.find_binary = [&](Pkg& p) { bins.find_for(p, host, tree, !a.opt.usepkgonly); };
        // A library is linked from here and used there: both have to be of the same kind (gnutls wanted libleancrypto.so.1,
        // and the new system had only libleancrypto.so.1.9; 2026-12-27).
        std::vector<Atom> same = libraries_there(r);
        Result t = Resolver(cfg, tree, host, o).solve({}, same, world, builders);
        int n = t.merges.size();
        for (auto& m : r.merges) {
            for (auto* v : {&m.needs, &m.parents})
                for (int& k : *v) k += n;
            for (int k = 0; k < n; ++k) m.needs.push_back(k);
        }
        for (auto& m : t.merges) m.host = true;
        r.merges.insert(r.merges.begin(), t.merges.begin(), t.merges.end());
        auto join_to = [](auto& x, auto& y) {
            for (auto& i : y)
                x.push_back(i);
        };
        join_to(r.errors, t.errors), join_to(r.changes, t.changes), join_to(r.skipped, t.skipped), join_to(r.blocks, t.blocks), join_to(r.remarks, t.remarks);
    }

    int merge();
    int carry_out(std::vector<Merge>& plan, const std::vector<Atom>& favorites);
    // What the builds that run at the same time know of each other.
    struct Floor {
        std::mutex m, merging; // for everything here and in the plan; for installing, one after the other
        std::condition_variable cv;
        std::vector<char> compiling; // from its start until it is built
        std::vector<char> holding;   // built, and waits until nothing is compiled any more
    };
    bool one(Merge& m, size_t i, size_t n, Floor& floor, bool basic, std::string& failed_log);
    bool one(Merge& m, size_t i, size_t n, Floor& floor, bool basic, std::string& failed_log, bool& too_big);
    int unmerge();
    int depclean(bool prune);
    int search();
    int info();
    int config();
    int quickpkg();
    void backup(Pkg& p, const Pkg* next = nullptr, bool on_host = false);
    int deselect();
    int regen();
    int check_metadata();
    void say_messages();
};

// ---- building and installing ---------------------------------------------------
std::string tail(const std::string& file, int lines) {
    auto t = read_file(file);
    if (!t) return {};
    size_t i = t->size();
    while (lines-- > 0 && i > 0 && i != std::string::npos) i = i < 2 ? std::string::npos : t->rfind('\n', i - 2);
    return i == std::string::npos ? *t : t->substr(i + (i > 0));
}

// Looks at what is about to be merged. True: something installed would break, and that is not wanted.
bool Session::may_break(Job& j, const Merge& m, const std::string& of) {
    std::string how = a.abi.empty() ? cfg.get("ALM_ABI", "stop") : a.abi;
    if (how == "no" || a.buildpkgonly || a.fetchonly) return false;
    Installed& here = m.host ? host : inst;
    std::vector<Breakage> v;
    {
        std::shared_lock g(here.lock);
        v = check_abi(m.host ? ctx.cfg : cfg, here, j.image, here.in_slot(m.pkg->cp, m.pkg->slot));
    }
    std::vector<Breakage> hurt, own;
    {
        std::lock_guard g(notes_lock);
        for (auto& b : v)
            if (b.package.empty() && b.symbols.empty()) lacking.push_back({of + " " + m.pkg->cpv(), m.host ? "" : cfg.root, b});
            else if (b.package.empty()) own.push_back(b);
            else if (!leaving.contains(b.package)) hurt.push_back(b); // those are new in a moment anyway
    }
    if (hurt.empty() && own.empty()) return false;
    std::string s, cpv = m.pkg->cpv();
    if (!hurt.empty()) s += " * " + of + " " + cpv + " no longer has what installed programs use:\n" + describe(hurt);
    if (!own.empty()) s += " * " + of + " " + cpv + " uses what the installed libraries do not have:\n" + describe(own);
    bool stop = how == "stop" && !hurt.empty();
    std::lock_guard g(notes_lock);
    for (auto& b : hurt)
        for (Pkg* p : here.all)
            if (p->cpv() == b.package) abi_broken.insert(p->slot_key());
    if (stop) s += " * It was not installed.\n";
    abi_notes += s;
    std::fputs(s.c_str(), stderr);
    return stop;
}

bool Session::one(Merge& m, size_t i, size_t n, Floor& floor, bool basic, std::string& failed_log) {
    bool too_big = false;
    if (one(m, i, n, floor, basic, failed_log, too_big)) return true;
    if (!too_big || interrupted()) return false;
    std::fprintf(stderr, " * %s did not fit into the memory; it is built again on the disk\n", m.pkg->cpv().c_str());
    return one(m, i, n, floor, basic, failed_log, too_big);
}
// `too_big`: comes back true when a build in memory had too little room; given true, it stays on the disk.
bool Session::one(Merge& m, size_t i, size_t n, Floor& floor, bool basic, std::string& failed_log, bool& too_big) {
    Pkg& p = *m.pkg;
    // A finished build of the very same thing saves this one.
    std::string made_of;
    if (p.binary.empty() && (shared.reading() || shared.writing())) {
        Job look(ctx, p, Job::Source);
        aim(look, m);
        made_of = shared.inputs(look);
        std::string why, file;
        if (shared.reading() && !made_of.empty()) file = shared.find(SharedCache::key(made_of), p.cpv(), fetcher, ctx.quiet ? cfg.conf("/var/log/emerge-fetch.log") : "", why);
        if (!why.empty()) std::fprintf(stderr, " * Not taken from the shared cache: %s\n", why.c_str());
        if (!file.empty()) std::fprintf(stderr, ">>> %s was built already, taken from the shared cache\n", p.cpv().c_str()), p.binary = file;
    }
    struct Gone { // the copy is of no use afterwards
        std::string f;
        ~Gone() {
            if (!f.empty()) unlink(f.c_str());
        }
    } gone{!made_of.empty() ? p.binary : ""};
    bool bin = !p.binary.empty();
    auto began = std::chrono::steady_clock::now();
    double waited = Pace::waited();
    std::string of = "(" + std::to_string(i + 1) + " of " + std::to_string(n) + ")", name = p.cpv() + "::" + std::string(cfg.repo_name(p));
    auto line = [&](const std::string& s) { std::fprintf(stderr, "%s\n", s.c_str()); };
    Installed& here = m.host ? host : inst;
    Merger& merger = m.host ? host_merger : this->merger;
    std::string where = m.host ? "/" : cfg.root + "/";
    history(" >>> emerge " + of + " " + p.cpv() + " to " + where);
    if (!Screen::now()) line((bin ? ">>> Emerging binary " : ">>> Emerging ") + of + " " + name);
    Job j(ctx, p, bin ? Job::Binary : Job::Source);
    if (a.noconfmem) j.features.insert("noconfmem");
    aim(j, m);
    if (ctx.quiet) j.say = [&](const std::string& s) { append_file(j.log, s + "\n"); };
    make_dirs(dir_name(j.dir), 0775);
    Lock build_lock(dir_name(j.dir) + "/." + p.pf() + ".portage_lockfile", "another build of " + p.cpv());
    if (!bin && !too_big && !j.has("keepwork") && !j.has("keeptemp") && !j.has("noclean") && j.tmp == ctx.tmp) {
        const auto downloads = fetcher.total(j);
        // Who inherits check-reqs knows that it needs a lot.
        const bool unclear = !downloads || j.properties.contains(sv("live")) || (std::string(p.meta("_eclasses_")) + std::string(p.meta("INHERITED"))).find("check-reqs") != std::string::npos;
        const uint64_t before = BuildTimes(cfg).of(p.cp).disk;
        j.ram_need = InRam::expected(before, downloads.value_or(0), unclear), j.ram_measured = before != 0;
    }
    too_big = false;
    j.prepare_dirs();
    struct Free { // when something throws; a build that failed is kept by broken()
        Job& j;
        ~Free() {
            if (j.in_ram) InRam::leave(j.dir);
        }
    } free_it{j};
    Screen::log(j.log);
    auto broken = [&] {
        if (j.in_ram) try {
                InRam::to_disk(j.dir, !interrupted());
                j.in_ram = false;
            } catch (const std::exception& e) {
                line(std::string(" * ") + e.what());
                j.in_ram = false; // and stays
            }
        failed_log = j.log;
        if (ctx.quiet) line(tail(j.log, 40));
        line(" * Failed " + of + " " + p.cpv() + ", the log is " + j.log);
        history(" === " + of + " failed: " + p.cpv());
        if (auto t = j.messages(); !t.empty()) (m.host ? host_elog : elog).add(p.cpv(), t);
        return false;
    };
    {
        std::shared_lock g(here.lock);
        std::vector<std::string> v;
        for (Pkg* q : here.versions(p.cp))
            if (q->slot == p.slot || q->ver == p.ver) v.push_back(q->ver);
        j.replacing = join(v);
    }
    if (bin) {
        std::string file = bins.bring(p.binary, fetcher, ctx.quiet ? j.log : "");
        bins.unpack(file, j);
        if (exists(j.info + "/environment.bz2")) j.use_environment(j.info + "/environment.bz2");
        j.restrict.clear();
        each_word(read_file(j.info + "/RESTRICT").value_or(""), [&](sv w) { j.restrict.emplace(w); });
        j.ebuild = j.info + "/" + p.pf() + ".ebuild";
        if (j.defines("setup") && !j.phase("setup")) return broken();
    } else {
        if (!fetcher.fetch(j)) return broken();
        history(" === " + of + " Compiling/Merging (" + p.cpv() + "::" + j.ebuild + ")");
        began = std::chrono::steady_clock::now();
        // The build directory is largest before the work is removed, which build() does at its end.
        std::atomic<uint64_t> most{0};
        bool built;
        {
            std::jthread measure([&](std::stop_token t) {
                auto next = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (!t.stop_requested()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    if (std::chrono::steady_clock::now() < next) continue;
                    auto t0 = std::chrono::steady_clock::now();
                    most = std::max<uint64_t>(most, disk_usage(j.dir));
                    auto took = std::chrono::steady_clock::now() - t0;
                    next = std::chrono::steady_clock::now() + std::max<std::chrono::steady_clock::duration>(std::chrono::seconds(5), took * 50);
                }
            });
            built = j.build();
        }
        if (!built && j.in_ram && !interrupted() && InRam::full(j.dir, j.log)) return too_big = true, j.clean(), false;
        if (!built) return broken();
        BuildTimes::record(cfg, p.cpv(), std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count() - (Pace::waited() - waited),
                           std::max<uint64_t>(most, disk_usage(j.dir)), std::strtoull(read_file(j.info + "/SIZE").value_or("0").c_str(), nullptr, 10));
        if (shared.writing() && !made_of.empty()) {
            std::string f = bins.create(j, j.dir + "/shared"), wrong = shared.add(made_of, p.cpv(), f);
            remove_tree(j.dir + "/shared");
            if (!wrong.empty()) line(" * Not put into the shared cache: " + wrong);
        }
        bool live = j.properties.contains(sv("live"));
        if (a.buildpkg || (j.has("buildpkg") && !(live && !j.has("buildpkg-live")))) j.say(">>> Packed " + bins.create(j));
        if (auto d = cfg.get("PORTAGE_LOGDIR"); !d.empty()) {
            std::string to = cfg.conf(d) + "/" + std::string(p.category()) + ":" + p.pf() + ":" + std::to_string(std::time(nullptr)) + ".log";
            struct stat st;
            if (!stat(j.log.c_str(), &st)) make_dirs(dir_name(to)), clone_file(j.log, to, st);
        }
    }
    if (a.buildpkgonly) {
        if (!j.has("noclean")) j.clean();
        return true;
    }
    {
        std::unique_lock g(floor.m);
        floor.compiling[i] = 0;
        floor.cv.notify_all();
        auto others = [&] { return std::count(floor.compiling.begin(), floor.compiling.end(), 1); };
        if (basic && others()) { // see Turns
            Screen::state("wait");
            if (!Screen::now()) line(">>> Built " + of + " " + name + "; it is installed when nothing is compiled with the old one any more");
            floor.holding[i] = 1;
            while (others() && !interrupted()) floor.cv.wait_for(g, std::chrono::seconds(1));
            floor.holding[i] = 0;
        }
    }
    if (may_break(j, m, of)) {
        if (!bin && !a.buildpkg && !j.has("buildpkg")) line(" * What was built is kept: " + bins.create(j));
        return broken();
    }
    {
        Screen::state("wait");
        std::unique_lock g(floor.merging);
        if (interrupted()) return false;
        Screen::state("install");
        if (!Screen::now()) line(">>> Installing " + of + " " + name);
        history(" === " + of + " Merging (" + p.cpv() + "::" + (bin ? p.binary : j.ebuild) + ")");
        if (ctx.quiet) merger.say = [&](const std::string& s) { append_file(j.log, s + "\n"); };
        struct Back {
            Merger& m;
            ~Back() { m.say = [](const std::string& s) { std::fprintf(stderr, "%s\n", s.c_str()); }; }
        } back{merger};
        if (m.old) backup(*m.old, &p, m.host);
        for (Pkg* u : m.uninstall) backup(*u, nullptr, m.host);
        if (!merger.merge(j, m.uninstall)) return g.unlock(), broken();
        for (Pkg* u : m.uninstall) merger.unmerge(*u);
        if (!bin && !m.host) try {
                keep_recipe(cfg, p, j.ebuild); // to compare the next version with
            } catch (const std::exception&) {}
        if (!merger.postinst_ok) return g.unlock(), broken(); // it is installed, but not as it should be
    }
    if (!j.has("noclean")) j.clean();
    history(" ::: completed emerge " + of + " " + p.cpv() + " to " + where);
    line(">>> Completed " + of + " " + name + (bin ? "" : ", " + duration(std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count())));
    return true;
}

int Session::carry_out(std::vector<Merge>& plan, const std::vector<Atom>& favorites) {
    size_t n = plan.size();
    handle_signals();
    take_it_easy(cfg);
    InRam::parse(cfg.get("ALM_TMPFS")); // a mistake there is said now, not in the middle
    auto looks = Screen::style(a.bars.empty() ? cfg.get("ALM_BARS") : a.bars);
    const char* term = getenv("TERM");
    bool bars = looks != Screen::None && isatty(1) && isatty(2) && term && std::strcmp(term, "dumb") && !a.quiet && a.quiet_build.value_or(true);
    for (auto& m : plan) bars = bars && (" " + squeeze(m.pkg->meta("PROPERTIES")) + " ").find(" interactive ") == std::string::npos;
    ctx.quiet = a.quiet_build.value_or(a.jobs > 1 || a.quiet || bars);
    for (auto& m : plan) { // before anything is built, everything may object
        bool bin = !m.pkg->binary.empty();
        if (a.fetchonly || !Job(ctx, *m.pkg, Job::Source).defines("pretend")) continue;
        Job j(ctx, *m.pkg, bin ? Job::Binary : Job::Source);
        aim(j, m);
        j.prepare_dirs();
        if (bin) {
            bins.unpack(bins.bring(m.pkg->binary, fetcher), j);
            if (exists(j.info + "/environment.bz2")) j.use_environment(j.info + "/environment.bz2");
            j.ebuild = j.info + "/" + m.pkg->pf() + ".ebuild";
        }
        bool q = ctx.quiet;
        ctx.quiet = false;
        std::vector<std::string> v;
        for (Pkg* o : (m.host ? host : inst).versions(m.pkg->cp))
            if (o->slot == m.pkg->slot) v.push_back(o->ver);
        j.replacing = join(v);
        bool ok = j.phase("pretend");
        ctx.quiet = q;
        j.clean();
        if (!ok) return 1;
    }
    std::vector<int> state(n, 0); // 0 waiting, 1 running, 2 done, 3 failed, 4 left out
    Floor floor;
    auto& [m, merging, cv, compiling, holding] = floor;
    compiling.assign(n, 0), holding.assign(n, 0);
    const Turns turns(cfg, plan, BuildTimes(cfg), a.jobs, apart() || a.fetchonly || a.buildpkgonly);
    std::vector<std::chrono::steady_clock::time_point> since(n);
    bool told = false;
    std::vector<std::pair<size_t, std::string>> failed;
    int running = 0;
    auto save_rest = [&] { // for --resume
        std::string s;
        for (auto& f : favorites) s += "favorite " + f.str() + "\n";
        if (a.oneshot) s += "oneshot\n";
        if (apart()) s += "root " + cfg.root + "\n";
        for (size_t i = 0; i < n; ++i)
            if (state[i] != 2) s += (plan[i].host ? "host " : "merge ") + plan[i].pkg->cpv() + "::" + std::string(cfg.repo_name(*plan[i].pkg)) + "\n";
        make_dirs(dir_name(resume_file()));
        if (s.find("merge ") == std::string::npos && s.find("host ") == std::string::npos) unlink(resume_file().c_str());
        else write_file(resume_file(), s, 0644);
    };
    if (!a.fetchonly && !a.buildpkgonly && !a.no_snapshot && !apart()) {
        std::string what = "before installing " + std::to_string(n) + (n == 1 ? " package: " : " packages: ");
        for (size_t i = 0; i < std::min<size_t>(n, 4); ++i) what += (i ? ", " : "") + plan[i].pkg->cpv();
        bool update = std::any_of(plan.begin(), plan.end(), [](auto& m) { return !m.host && m.old && m.old->ver != m.pkg->ver; });
        if (!snapshot_before(cfg, what + (n > 4 ? ", ..." : ""), update)) return 1;
    }
    for (auto& m : plan) {
        if (m.old) leaving.insert(m.old->cpv());
        for (Pkg* u : m.uninstall) leaving.insert(u->cpv());
    }
    std::optional<Screen> screen;
    if (bars) {
        BuildTimes times(cfg);
        std::vector<double> guess;
        for (auto& m : plan) guess.push_back(m.pkg->binary.empty() && !a.fetchonly ? times.of(m.pkg->cp).seconds : 5);
        screen.emplace(n, looks, guess, a.fetchonly);
    }
    std::optional<Pace> pace;
    pace.emplace(a.fetchonly ? Pace::Rules{} : Pace::parse(a.pause_given ? a.pause : cfg.get("ALM_PAUSE")), [&](const std::string& s) {
        if (screen) screen->note(s.find("Waiting") == std::string::npos ? "" : s.substr(4));
        std::fprintf(stderr, "%s\n", s.c_str());
    });
    if (!a.fetchonly && !a.buildpkgonly) save_rest();
    // Sources of later packages arrive while the first ones are built.
    std::jthread ahead;
    if (!a.fetchonly && (" " + squeeze(cfg.get("FEATURES")) + " ").find(" parallel-fetch ") != std::string::npos && n > 1)
        ahead = std::jthread([&](std::stop_token stop) {
            for (size_t i = 1; i < n && !stop.stop_requested() && !interrupted(); ++i) try {
                    Pkg& p = *plan[i].pkg;
                    std::string log = cfg.conf("/var/log/emerge-fetch.log");
                    if (!p.binary.empty()) {
                        bins.bring(p.binary, fetcher, log);
                        continue;
                    }
                    Job j(ctx, p, Job::Source);
                    if (j.restrict.contains(sv("fetch")) || !fetcher.missing(j)) continue;
                    j.log = log;
                    j.say = [&](const std::string& s) { append_file(log, s + "\n"); };
                    fetcher.fetch(j);
                } catch (const std::exception&) {} // the build will try again and say what is wrong
        });
    auto worker = [&] {
        std::unique_lock g(m);
        for (;;) {
            bool open = false;
            std::vector<char> can(n, 0);
            for (size_t i = 0; i < n; ++i) {
                if (state[i]) continue;
                bool ready = true;
                for (int d : plan[i].needs) {
                    if (state[d] >= 3) { // cannot work without it
                        state[i] = 4;
                        std::fprintf(stderr, " * Left out, because %s failed: %s\n", plan[d].pkg->cpv().c_str(), plan[i].pkg->cpv().c_str());
                        ready = false;
                        cv.notify_all();
                        break;
                    }
                    ready = ready && state[d] == 2;
                }
                if (state[i] == 4) {
                    i = size_t(-1); // others may depend on this one
                    continue;
                }
                open = true;
                can[i] = ready;
            }
            size_t pick = n;
            // One that waits to be installed leaves its place to another.
            if (running - int(std::count(holding.begin(), holding.end(), 1)) < turns.jobs) {
                std::vector<char> busy(n, 0);
                std::vector<double> left(n, 0);
                for (size_t i = 0; i < n; ++i) {
                    busy[i] = state[i] == 1;
                    if (compiling[i]) left[i] = std::max(0.0, turns.seconds[i] - std::chrono::duration<double>(std::chrono::steady_clock::now() - since[i]).count());
                }
                bool kept = false;
                pick = turns.pick(can, busy, left, &kept);
                if (kept && pick == n && !told) {
                    for (size_t i = 0; i < n; ++i)
                        if (busy[i] && turns.basic[i] && !screen) std::fprintf(stderr, " * The rest waits for %s: what is compiled now would be compiled again after it\n", plan[i].pkg->cpv().c_str());
                    told = true;
                }
            }
            bool stop = interrupted() || (!failed.empty() && !a.keep_going);
            if (!open || stop) return;
            double load[1] = {0};
            if (pick < n && a.load > 0 && running > 0 && getloadavg(load, 1) == 1 && load[0] >= a.load) pick = n;
            if (pick == n) {
                cv.wait_for(g, std::chrono::seconds(2));
                continue;
            }
            state[pick] = 1, ++running;
            compiling[pick] = turns.source[pick], since[pick] = std::chrono::steady_clock::now();
            if (turns.basic[pick]) told = false;
            g.unlock();
            if (screen) screen->start(pick, plan[pick].pkg->cpv());
            std::string old = plan[pick].old ? plan[pick].old->cpv() : "";
            std::string log;
            bool ok = false;
            try {
                if (a.fetchonly) {
                    Job j(ctx, *plan[pick].pkg, Job::Source);
                    if (!plan[pick].pkg->binary.empty()) bins.bring(plan[pick].pkg->binary, fetcher), ok = true;
                    else ok = fetcher.fetch(j);
                } else ok = one(plan[pick], pick, n, floor, turns.basic[pick], log);
            } catch (const std::exception& e) {
                std::fprintf(stderr, " * %s: %s\n", plan[pick].pkg->cpv().c_str(), e.what());
            }
            if (ok && !a.oneshot && !a.fetchonly && !a.buildpkgonly && a.select)
                for (auto& f : favorites)
                    if (f.cp == plan[pick].pkg->cp && matches(cfg, *plan[pick].pkg, f, nullptr, false)) {
                        std::lock_guard mg(merging);
                        remember(f, *plan[pick].pkg);
                    }
            if (screen) screen->finish(pick, ok);
            if (std::lock_guard ng(notes_lock); !ok && !old.empty()) leaving.erase(old); // it stays
            g.lock();
            --running, compiling[pick] = 0, holding[pick] = 0;
            state[pick] = ok ? 2 : 3;
            if (!ok) failed.emplace_back(pick, log);
            if (!a.fetchonly && !a.buildpkgonly) save_rest();
            cv.notify_all();
        }
    };
    {
        std::vector<std::jthread> pool;
        const int extra = std::count(turns.basic.begin(), turns.basic.end(), 1) ? 1 : 0; // for one that waits
        for (int k = 0; k < std::clamp(a.fetchonly ? 1 : a.jobs + (a.jobs > 1 ? extra : 0), 1, int(n)); ++k) pool.emplace_back(worker);
    }
    if (ahead.joinable()) ahead.request_stop(), ahead.join();
    pace.reset(), screen.reset();
    say_messages();
    std::erase_if(lacking, [&](auto& l) {
        for (const char* d : {"/usr/lib64/", "/usr/lib/", "/lib64/", "/lib/", "/usr/local/lib64/", "/usr/local/lib/"})
            if (exists(l.root + d + l.what.library)) return true;
        for (auto& c : list_dir(l.root + "/var/db/pkg")) // or a directory of its own
            for (auto& n : list_dir(l.root + "/var/db/pkg/" + c)) {
                std::string file = l.root + "/var/db/pkg/" + c + "/" + n + "/PROVIDES";
                if (auto t = read_file(file); t && (" " + *t + " ").find(" " + l.what.library) != std::string::npos) return true;
            }
        return false;
    });
    for (size_t i = 0; i < lacking.size();) {
        std::vector<Breakage> v;
        size_t k = i;
        for (; k < lacking.size() && lacking[k].of == lacking[i].of; ++k) v.push_back(lacking[k].what);
        abi_notes += " * " + lacking[i].of + " uses what the installed libraries do not have:\n" + describe(v), i = k;
    }
    if (!abi_notes.empty()) {
        std::fprintf(stderr, "\n * Libraries and programs that do not fit together:\n%s", abi_notes.c_str());
        if (!abi_broken.empty()) std::fprintf(stderr, " * Rebuild what uses them together with the new version: alm --oneshot %s ...\n * or install it all the same: --usepkg --abi=warn\n", join({abi_broken.begin(), abi_broken.end()}).c_str());
    }
    if (!failed.empty() || std::count(state.begin(), state.end(), 4)) {
        std::fprintf(stderr, "\n * %zu of %zu packages failed:\n", failed.size(), n);
        for (auto& [i, log] : failed) std::fprintf(stderr, " *   %s%s\n", plan[i].pkg->cpv().c_str(), log.empty() ? "" : (", log: " + log).c_str());
        for (size_t i = 0; i < n; ++i)
            if (state[i] == 4) std::fprintf(stderr, " *   %s (left out)\n", plan[i].pkg->cpv().c_str());
        if (!interrupted()) return 1;
    }
    if (interrupted()) return std::fputs("\nInterrupted; --resume continues.\n", stderr), 130;
    return 0;
}

// What packages wanted to tell, once more at the end, and in the elog files.
void Session::say_messages() {
    merger.proposals += std::exchange(host_merger.proposals, 0);
    elog.finish();
    host_elog.finish();
}

int Session::merge() {
    using clock = std::chrono::steady_clock;
    auto t0 = clock::now();
    std::vector<Atom> args, asked, world;
    std::vector<std::string> set_names;
    std::vector<Merge> plan;
    Args& opts = const_cast<Args&>(a);
    if (a.opt.usepkg) {
        bins.load_local();
        if (a.getbinpkg) bins.load_remote(fetcher, !a.pretend);
        if (a.opt.usepkgonly) tree.binaries = [&](sv cp) { return bins.all_of(cp); };
        opts.opt.find_binary = [&](Pkg& p) { bins.find_for(p, inst, tree, !a.opt.usepkgonly); };
    }
    if (apart()) opts.opt.elsewhere = a.root_deps != "yes", opts.opt.no_old_depend = a.root_deps == "rdeps";
    int bad = 0;
    size_t base_waits = 0;
    if (a.resume) {
        auto t = read_file(resume_file());
        if (!t) fail("there is nothing to resume");
        bool first = true;
        std::string root;
        each_line(*t, [&](sv l) {
            if (l.starts_with("root ")) root = l.substr(5);
        });
        if (root != cfg.root) fail("the list to resume is for " + (root.empty() ? "/" : root) + "; add --root");
        each_line(*t, [&](sv l) {
            if (l == "oneshot") opts.oneshot = true;
            else if (l.starts_with("favorite ")) {
                if (auto x = parse_atom(l.substr(9))) args.push_back(*x);
            } else if (l.starts_with("merge ") || l.starts_with("host ")) {
                if (std::exchange(first, false) && a.skipfirst) return;
                std::string name(l.substr(l.find(' ') + 1));
                auto x = parse_atom("=" + name);
                if (!x) return;
                Merge m;
                m.host = l[0] == 'h';
                Installed& there = m.host ? host : inst;
                for (Pkg* p : tree.versions(x->cp))
                    if (!m.pkg && matches(cfg, *p, *x, nullptr, false)) m.pkg = p;
                if (!m.pkg) fail(name + " is not available any more");
                cfg.compute_flags(*m.pkg);
                if (a.opt.usepkg) bins.find_for(*m.pkg, there, tree, !a.opt.usepkgonly);
                m.old = there.in_slot(m.pkg->cp, m.pkg->slot);
                m.new_slot = !m.old && !there.versions(m.pkg->cp).empty();
                if (!plan.empty()) m.needs.push_back(plan.size() - 1);
                plan.push_back(m);
            }
        });
        Result r;
        r.merges = plan;
        show(r, a.verbose);
    } else {
        sets.load("world", world);
        // While only ports are asked for, the base stays as it is.
        Base base = apart() ? Base{} : Base::read(cfg);
        std::unordered_set<Pkg*> fixed;
        bool open = a.base || !base.on;
        if (base.on) fixed = base.members(cfg, as_installed(inst));
        for (auto& n : a.names) {
            if (n[0] == '@') {
                std::string s = n.substr(1);
                if (!open && (s == "system" || s == "base" || s == "profile")) fail(n + " is the base; to change it: alm --base ...");
                if (s == "preserved-rebuild") open = true; // the same versions again, so that they use the new library
                if (s == "preserved-rebuild") { // whoever still uses a library that was kept for it
                    PreservedLibs reg(cfg);
                    std::vector<std::string> files;
                    for (auto& [k, r] : reg.recs) files.insert(files.end(), r.paths.begin(), r.paths.end());
                    LinkMap map(cfg, inst, "", files);
                    std::vector<std::string> users;
                    for (auto& f : files)
                        for (auto* o : map.consumers(f, [](auto&) { return true; })) users.insert(users.end(), o->paths.begin(), o->paths.end());
                    std::set<Pkg*> who;
                    for (auto& [p, f] : merger.owners(users)) who.insert(p);
                    for (Pkg* p : who) {
                        bool keeper = false; // the kept library itself does not count
                        for (auto& [k, r] : reg.recs) keeper = keeper || (r.cpv == p->cpv() && k == p->slot_key());
                        if (keeper && who.size() > 1) continue;
                        Atom x;
                        x.cp = p->cp, x.slot = p->slot;
                        args.push_back(x);
                    }
                    opts.oneshot = true;
                    continue;
                }
                sets.load(s, asked);
                if (s != "world" && s != "system" && s != "selected" && s != "profile" && s != "selected-packages") set_names.push_back(n);
                continue;
            }
            args.push_back(resolve_name(n, false));
            if (!open)
                for (Pkg* p : fixed)
                    if (p->cp == args.back().cp && (args.back().slot.empty() || args.back().slot == p->slot) && !a.opt.noreplace)
                        fail(p->cpv() + " belongs to the base; to change it: alm --base " + n);
        }
        if (args.empty() && asked.empty()) return std::puts("\nNothing to merge."), 0;
        Result r;
        if (a.nodeps) {
            auto all = args;
            all.insert(all.end(), asked.begin(), asked.end());
            for (auto& x : all) {
                Merge m;
                for (Pkg* p : tree.versions(x.cp)) {
                    if (m.pkg || !matches(cfg, *p, x, nullptr, false) || !cfg.is_visible(*p)) continue;
                    cfg.compute_flags(*p);
                    if (a.opt.usepkg) bins.find_for(*p, inst, tree, !a.opt.usepkgonly);
                    if (!a.opt.usepkgonly || !p->binary.empty()) m.pkg = p;
                }
                if (!m.pkg) {
                    r.errors.push_back("nothing to merge for " + x.str());
                    continue;
                }
                m.old = inst.in_slot(m.pkg->cp, m.pkg->slot);
                m.new_slot = !m.old && !inst.versions(m.pkg->cp).empty();
                r.merges.push_back(m);
            }
        } else {
            Options o = opts.opt, whole = opts.opt;
            if (base.on) base.bind(cfg, inst, o, open), base.bind(cfg, inst, whole, true);
            Resolver solver(cfg, tree, inst, o);
            r = solver.solve(args, asked, world);
            if (!open && (!r.errors.empty() || (a.opt.update && !asked.empty()))) { // what would be if the base might change?
                Result free = Resolver(cfg, tree, inst, whole).solve(args, asked, world);
                std::vector<std::string> v;
                for (auto& m : free.merges)
                    if (m.old && fixed.contains(m.old)) v.push_back(m.pkg->cpv() + (m.pkg->ver == m.old->ver ? " (built again)" : " (now " + m.old->ver + ")"));
                if (!r.errors.empty() && free.errors.empty() && !v.empty()) {
                    r.errors.push_back("this needs a change of the base, which ports may not make: " + join(v, ", "));
                    r.errors.push_back("if you want it: alm --base with the same request");
                } else if (r.errors.empty() && !v.empty()) base_waits = v.size();
            }
            if (apart() && r.errors.empty()) add_tools(r);
        }
        if (base.on)
            for (auto& x : base.objections(cfg, inst, r.merges, open)) r.errors.push_back(x);
        if (a.onlydeps) {
            std::vector<int> to(r.merges.size(), -1);
            std::vector<Merge> rest;
            for (size_t i = 0; i < r.merges.size(); ++i) {
                bool arg = std::any_of(args.begin(), args.end(), [&](auto& x) { return x.cp == r.merges[i].pkg->cp && matches(cfg, *r.merges[i].pkg, x, nullptr, false); });
                if (arg) continue;
                to[i] = rest.size();
                rest.push_back(r.merges[i]);
            }
            for (auto& m : rest) {
                std::vector<int> d;
                for (int k : m.needs)
                    if (to[k] >= 0) d.push_back(to[k]);
                m.needs = d;
            }
            r.merges = rest;
            opts.oneshot = true;
        }
        auto t1 = clock::now();
        if (a.unmask_only) return show_changes(r), r.errors.empty() ? 0 : 1;
        bad = show(r, a.verbose);
        if (!a.pretend && !r.changes.empty() && r.errors.empty() && r.blocks.empty()) {
            if (a.unmask_continue || a.unmask_write || a.ask) need_root();
            bool yes = a.unmask_continue || a.unmask_write;
            if (a.ask) yes = confirm("Would you like to add these changes to your configuration?");
            if (yes) write_changes(r, a.unmask_continue);
            if (yes && a.unmask_continue) bad = 0;
        }
        if (a.timing)
            std::fprintf(stderr, "\nresolve %.1f ms (%d passes, %zu in graph, %zu ebuilds read)\n",
                         std::chrono::duration<double, std::milli>(t1 - t0).count(), r.passes, r.graph, tree.loaded);
        plan = std::move(r.merges);
        if (base_waits) std::printf("\nThe base has %zu packages to update or build again; ports leave them alone. To see them: alm --base -puDN @base\n", base_waits);
    }
    if (!bad && !plan.empty() && cfg.conf_root.empty() && !a.fetchonly && (a.verbose || a.ask || !a.pretend)) {
        std::string dir = ctx.tmp;
        BuildTimes times(cfg);
        for (auto& l : times.summary(plan, Turns(cfg, plan, times, a.jobs, apart()), dir, cfg.root.empty() ? "/" : cfg.root)) std::printf("%s\n", l.c_str());
        std::fflush(stdout);
    }
    std::string changed;
    if (!bad && !plan.empty() && cfg.conf_root.empty() && (a.recipes || a.ask)) changed = say_changes(plan, colours(1));
    if (a.recipes) std::fputs(changed.empty() ? "\nThe recipes are the same as when these were built.\n" : ("\n" + changed).c_str(), stdout), std::fflush(stdout);
    if (a.pretend || bad) return bad;
    if (plan.empty()) {
        if (!a.oneshot && a.select && !a.fetchonly && ctx.root && cfg.conf_root.empty())
            for (auto& x : args)
                for (Pkg* p : inst.versions(x.cp))
                    if (matches(cfg, *p, x, nullptr, false)) {
                        remember(x, *p);
                        break;
                    }
        return std::puts("Nothing to do."), 0;
    }
    need_root();
    if (a.ask) {
        size_t odd = 0;
        for (size_t at = 0; (at = changed.find("  ! ", at)) != std::string::npos; ++at) odd += at && (changed[at - 1] == '\n' || changed[at - 1] == 'm'); // the end of a colour
        if (!changed.empty() && !a.recipes)
            std::printf("\nSome recipes changed since they were built here%s. Answer d to see how.\n", odd ? (", " + std::to_string(odd) + " times where it is worth a look").c_str() : "");
        std::fflush(stdout);
        if (!confirm("Would you like to merge these packages?", changed)) return std::puts("Quitting."), 130;
    }
    history("Started emerge on: " + [] {
        char b[64];
        std::time_t t = std::time(nullptr);
        std::tm tm;
        localtime_r(&t, &tm);
        std::strftime(b, sizeof b, "%b %d, %Y %H:%M:%S", &tm);
        return std::string(b);
    }());
    history(" *** emerge " + join(a.names));
    int r = carry_out(plan, args);
    if (!r && !set_names.empty() && !a.oneshot && a.select && !a.fetchonly && !a.buildpkgonly) {
        std::set<std::string> v(set_names.begin(), set_names.end());
        std::string f = cfg.host("/var/lib/portage/world_sets"), s;
        for (auto& l : cfg.lines(f)) v.insert(l);
        for (auto& l : v) s += l + "\n";
        write_file(f, s, 0644);
        describe({{set_names.begin(), set_names.end()}, {}, {}}, cfg.root);
    }
    history(r ? " *** exiting unsuccessfully with status '1'." : " *** exiting successfully.");
    history(" *** terminating.");
    if (!r && !a.fetchonly && !a.buildpkgonly) tell_about_kernels(cfg, plan);
    if (!a.fetchonly && !a.buildpkgonly) tell_about_news(ctx, inst);
    if (merger.proposals)
        std::fprintf(stderr, "\n * %d new versions of configuration files wait for dispatch-conf or etc-update.\n", merger.proposals);
    if (PreservedLibs reg(cfg); !a.fetchonly && std::any_of(reg.recs.begin(), reg.recs.end(), [](auto& x) { return !x.second.paths.empty(); }))
        std::fputs("\n * Old libraries were kept, because something still uses them. Rebuild that with: alm @preserved-rebuild\n", stderr);
    return r;
}

// ---- removing --------------------------------------------------------------------
int Session::unmerge() {
    std::vector<Pkg*> gone;
    for (auto& n : a.names) {
        std::vector<Atom> atoms;
        if (n[0] == '@') sets.load(n.substr(1), atoms);
        else atoms.push_back(resolve_name(n, true));
        bool any = false;
        for (auto& x : atoms)
            for (Pkg* p : inst.versions(x.cp))
                if (matches(cfg, *p, x, nullptr, true)) {
                    any = true;
                    if (std::find(gone.begin(), gone.end(), p) == gone.end()) gone.push_back(p);
                }
        if (!any) std::fprintf(stderr, "--- Couldn't find '%s' to unmerge.\n", n.c_str());
    }
    if (gone.empty()) return std::puts("\n>>> No packages selected for removal by unmerge"), 1;
    if (Base base = apart() || a.base ? Base{} : Base::read(cfg); base.on) {
        auto fixed = base.members(cfg, as_installed(inst));
        for (Pkg* p : gone)
            if (fixed.contains(p)) fail(p->cpv() + " belongs to the base; to remove it all the same: alm --base -C ...");
    }
    for (Pkg* p : gone) {
        std::printf(" %s\n", p->cpv().c_str());
        for (auto& s : cfg.system_set)
            if (s.cp == p->cp && inst.versions(p->cp).size() == 1) std::printf("   !!! this is part of the system set; removing it can break the system\n");
    }
    std::fflush(stdout);
    if (a.pretend) return 0;
    need_root();
    if (a.ask) {
        if (!confirm("Would you like to unmerge these packages?")) return 130;
    } else if (isatty(0)) {
        int s = std::atoi(cfg.get("CLEAN_DELAY", "5").c_str());
        std::fprintf(stderr, ">>> Waiting %d seconds before starting; Control-C stops it.\n", s);
        sleep(s);
    }
    handle_signals();
    if (!a.no_snapshot && !apart()) {
        std::string what = "before removing";
        for (size_t i = 0; i < std::min<size_t>(gone.size(), 4); ++i) what += (i ? ", " : " ") + gone[i]->cpv();
        if (!snapshot_before(cfg, what + (gone.size() > 4 ? ", ..." : ""))) return 1;
    }
    int bad = 0;
    for (size_t i = 0; i < gone.size() && !interrupted(); ++i) {
        std::string cpv = gone[i]->cpv(), cp(gone[i]->cp);
        std::vector<std::string> favorites; // world entries that would match nothing any more
        for (auto& l : cfg.lines(world_file())) {
            auto x = parse_atom(l);
            if (!x || x->cp != cp || !matches(cfg, *gone[i], *x, nullptr, true)) continue;
            bool other = false;
            for (Pkg* q : inst.versions(cp)) other = other || (q != gone[i] && matches(cfg, *q, *x, nullptr, true));
            if (!other) favorites.push_back(l);
        }
        history("=== Unmerging... (" + cpv + ")");
        backup(*gone[i]);
        bool ok = merger.unmerge(*gone[i]);
        history(ok ? " >>> unmerge success: " + cpv : " !!! unmerge FAILURE: " + cpv);
        bad += !ok;
        if (ok && !favorites.empty())
            edit_world([&](auto& v) {
                for (auto& f : favorites) v.erase(f);
            });
    }
    say_messages();
    return bad || interrupted() ? 1 : 0;
}

int Session::depclean(bool prune) {
    std::vector<Atom> world, args;
    sets.load("world", world);
    for (auto& n : a.names) args.push_back(resolve_name(n, true));
    auto is_arg = [&](const Pkg& p) {
        return std::any_of(args.begin(), args.end(), [&](auto& x) { return x.cp == p.cp && matches(cfg, p, x, nullptr, true); });
    };
    if (!args.empty() && !prune) // what was named may go, even when it is a favourite
        std::erase_if(world, [&](auto& w) {
            bool sys = std::any_of(cfg.system_set.begin(), cfg.system_set.end(), [&](auto& s) { return s.cp == w.cp; });
            return !sys && std::any_of(args.begin(), args.end(), [&](auto& x) { return x.cp == w.cp; });
        });
    if (prune) {
        // Here only the newest version of each package is safe, and whatever something else needs. The world file does not count.
        world.clear();
        for (Pkg* p : inst.all) {
            if (p->dir.empty()) continue;
            auto& all = inst.versions(p->cp);
            if (all.size() > 1 && all[0] != p && (args.empty() || is_arg(*p))) continue;
            if (auto x = parse_atom("=" + p->cpv())) world.push_back(*x);
        }
    }
    if (Base base = apart() ? Base{} : Base::read(cfg); base.on)
        for (Pkg* p : base.members(cfg, as_installed(inst))) { // also when a port would do in place of one of them
            Atom x;
            x.cp = p->cp, x.slot = p->slot;
            world.push_back(std::move(x));
        }
    Options o;
    o.installed_only = o.deep = true;
    o.with_bdeps = a.opt.with_bdeps;
    o.dynamic_deps = a.opt.dynamic_deps;
    Result r = Resolver(cfg, tree, inst, o).solve({}, world, world);
    std::vector<std::string> broken;
    for (auto& e : r.errors)
        // A member of a set that is not there is nothing to lose; a package that lacks something is.
        if (e.starts_with("unsatisfied") && e.find("(needed by argument or set)") == std::string::npos) broken.push_back(e);
    if (!broken.empty() && args.empty()) {
        std::puts("Dependencies of installed packages are not met, so it is not safe to tell what is needed:");
        for (auto& e : broken) std::printf("  %s\n", e.c_str());
        std::puts("Run: alm --update --newuse --deep --with-bdeps=y @world");
        return 1;
    }
    std::unordered_set<Pkg*> keep(r.kept.begin(), r.kept.end());
    std::vector<Pkg*> gone;
    for (Pkg* p : inst.all) {
        if (keep.contains(p) || p->dir.empty() || (!args.empty() && !is_arg(*p))) continue;
        if (prune && (inst.versions(p->cp).size() < 2 || inst.versions(p->cp)[0] == p)) continue;
        gone.push_back(p);
    }
    for (auto& x : args)
        for (Pkg* p : inst.versions(x.cp))
            if (keep.contains(p) && is_arg(*p) && !prune) {
                std::printf(" %s is still needed", p->cpv().c_str());
                std::string by;
                for (Pkg* q : r.kept)
                    for (int c = 0; c < DEP_CLASSES; ++c)
                        for (auto& d : deps_of(*q, DepClass(c)).atoms)
                            if (!d.blocker && d.cp == p->cp && matches(cfg, *p, d, q, false, true) && by.find(q->cpv()) == std::string::npos) by += " " + q->cpv();
                std::printf("%s%s\n", by.empty() ? "" : " by:", by.c_str());
            }
    // Whoever uses something goes before the thing it uses.
    std::sort(gone.begin(), gone.end(), [](Pkg* x, Pkg* y) { return x->cpv() < y->cpv(); });
    std::vector<Pkg*> order;
    std::unordered_set<Pkg*> seen;
    std::function<void(Pkg*)> visit = [&](Pkg* p) {
        if (!seen.insert(p).second) return;
        for (int c : {RDEPEND, PDEPEND, IDEPEND})
            for (auto& d : deps_of(*p, DepClass(c)).atoms)
                for (Pkg* q : gone)
                    if (!d.blocker && q->cp == d.cp && matches(cfg, *q, d, p, false, true)) visit(q);
        order.push_back(p);
    };
    for (Pkg* p : gone) visit(p);
    std::reverse(order.begin(), order.end());
    std::printf("\nInstalled: %zu, needed: %zu, to remove: %zu\n", inst.all.size(), keep.size(), gone.size());
    if (gone.empty()) return std::puts(">>> No packages selected for removal"), args.empty() ? 0 : 1;
    Args b = a;
    b.names.clear();
    for (Pkg* p : order) b.names.push_back("=" + p->cpv());
    if (!prune && !args.empty() && !a.pretend) {
        need_root();
    }
    Args& mine = const_cast<Args&>(a);
    std::swap(mine.names, b.names);
    int res = unmerge();
    std::swap(mine.names, b.names);
    return res;
}

// ---- looking around ----------------------------------------------------------------
// 2 * (letters in common blocks) / (all letters), blocks found longest first.
static double likeness(sv a, sv b) {
    std::function<size_t(sv, sv)> common = [&](sv x, sv y) -> size_t {
        size_t best = 0, bx = 0, by = 0;
        for (size_t i = 0; i < x.size(); ++i)
            for (size_t k = 0; k < y.size(); ++k) {
                size_t n = 0;
                while (i + n < x.size() && k + n < y.size() && x[i + n] == y[k + n]) ++n;
                if (n > best) best = n, bx = i, by = k;
            }
        return best ? best + common(x.substr(0, bx), y.substr(0, by)) + common(x.substr(bx + best), y.substr(by + best)) : 0;
    };
    if (a.empty() && b.empty()) return 1;
    size_t all = a.size() + b.size();
    if (2.0 * double(std::min(a.size(), b.size())) / double(all) < 0.8) return 0;
    return 2.0 * double(common(b, a)) / double(all);
}

int Session::search() {
    for (auto q : a.names) {
        std::string key = q;
        bool re = q.starts_with("%");
        if (re) q.erase(0, 1);
        bool with_cat = q.starts_with("@");
        if (with_cat) q.erase(0, 1);
        with_cat = with_cat || q.find('/') != std::string::npos;
        std::regex rx;
        if (re || q.find_first_of("^$*[]{}|?") != std::string::npos || q.find(".+") != std::string::npos) {
            try {
                rx = std::regex(q, std::regex::icase | std::regex::ECMAScript);
                re = true;
            } catch (const std::regex_error&) {
                if (re) fail("not a valid regular expression: " + q);
            }
        }
        std::string low = q;
        for (char& c : low) c = std::tolower(static_cast<unsigned char>(c));
        auto hit = [&](std::string s) {
            if (re) return std::regex_search(s, rx);
            for (char& c : s) c = std::tolower(static_cast<unsigned char>(c));
            return s.find(low) != std::string::npos;
        };
        // A name that is nearly the same counts as well; category and name are looked at one by one.
        auto close = [&](std::string s) {
            if (re) return false;
            for (char& c : s) c = std::tolower(static_cast<unsigned char>(c));
            size_t a1 = with_cat ? low.find('/') : sv::npos, b1 = with_cat ? s.find('/') : sv::npos;
            if (a1 == sv::npos || b1 == sv::npos) return !with_cat && likeness(low, s) >= 0.8;
            return likeness(sv(low).substr(0, a1), sv(s).substr(0, b1)) >= 0.8 && likeness(sv(low).substr(a1 + 1), sv(s).substr(b1 + 1)) >= 0.8;
        };
        int n = 0;
        std::printf("\n[ Results for search key : %s ]\nSearching...\n\n", key.c_str());
        for (auto& cat : tree.categories())
            for (auto& pn : tree.names(cat)) {
                std::string cp = cat + "/" + pn;
                bool name = hit(with_cat ? cp : pn) || close(with_cat ? cp : pn);
                if (!name && !a.descriptions) continue;
                Pkg *best = nullptr, *any = nullptr;
                for (Pkg* p : tree.versions(cp)) {
                    if (!any) any = p;
                    if (!best && cfg.is_visible(*p)) best = p;
                }
                Pkg* p = best ? best : any;
                if (!p || (!name && !hit(std::string(p->meta("DESCRIPTION"))))) continue;
                ++n;
                auto& have = inst.versions(cp);
                std::printf("*  %s%s\n      Latest version available: %s\n      Latest version installed: %s\n", cp.c_str(), best ? "" : " [ Masked ]",
                            p->ver.c_str(), have.empty() ? "[ Not Installed ]" : have[0]->ver.c_str());
                std::printf("      Homepage:      %s\n      Description:   %s\n      License:       %s\n\n", std::string(p->meta("HOMEPAGE")).c_str(),
                            std::string(p->meta("DESCRIPTION")).c_str(), std::string(p->license).c_str());
            }
        std::printf("[ Applications found : %d ]\n", n);
    }
    return 0;
}

int Session::info() {
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    std::string profile = real_path(cfg.conf("/etc/portage/make.profile"));
    if (size_t i = profile.find("/profiles/"); i != std::string::npos) profile = profile.substr(i + 10);
    std::printf("alembique (%s, %s)\n", profile.c_str(), cfg.arch.c_str());
    for (auto& r : cfg.repos)
        std::printf("\n%s\n    location: %s\n    priority: %d\n%s", r.name.c_str(), r.sys_path.c_str(), r.priority,
                    r.opts.contains("sync-uri") ? ("    sync-uri: " + r.opts.at("sync-uri") + "\n").c_str() : "");
    std::puts("");
    for (const char* cp : {"app-shells/bash", "dev-build/cmake", "dev-build/meson", "llvm-core/clang", "dev-lang/python", "sys-apps/sandbox", "sys-devel/binutils",
                           "sys-devel/gcc", "sys-libs/glibc"}) {
        std::string v;
        for (Pkg* p : inst.versions(cp)) v = p->ver + (v.empty() ? "" : ", ") + v;
        if (!v.empty()) std::printf("%-26s%s\n", (std::string(cp) + ":").c_str(), v.c_str());
    }
    std::puts("");
    for (const char* k : {"ACCEPT_KEYWORDS", "ACCEPT_LICENSE", "CBUILD", "CFLAGS", "CHOST", "CONFIG_PROTECT", "CONFIG_PROTECT_MASK", "CXXFLAGS", "DISTDIR",
                          "EMERGE_DEFAULT_OPTS", "FEATURES", "GENTOO_MIRRORS", "LANG", "LDFLAGS", "MAKEOPTS", "PKGDIR", "PORTAGE_TMPDIR", "SHELL", "USE"})
        std::printf("%s=\"%s\"\n", k, (sv(k) == "USE" ? cfg.global_use() : squeeze(cfg.get(k))).c_str());
    int r = 0;
    for (auto& n : a.names) {
        Atom x = resolve_name(n, true);
        for (Pkg* p : inst.versions(x.cp)) {
            if (!matches(cfg, *p, x, nullptr, true)) continue;
            std::printf("\n%s was built with the following:\nUSE=\"%s\"\n", p->cpv().c_str(), std::string(p->use).c_str());
            for (const char* k : {"CFLAGS", "CXXFLAGS", "LDFLAGS", "FEATURES"})
                if (auto v = read_file(p->dir + k)) std::printf("%s=\"%s\"\n", k, std::string(trim(*v)).c_str());
            std::fflush(stdout);
            Job j(ctx, *p, Job::InstalledPkg);
            if (!ctx.root || !j.defines("info")) continue;
            j.prepare_dirs();
            j.use_environment(p->dir + "environment.bz2");
            r = r || !j.phase("info");
            j.clean();
        }
    }
    return r;
}

int Session::config() {
    need_root();
    if (a.names.size() != 1) fail("--config needs one package");
    Atom x = resolve_name(a.names[0], true);
    std::vector<Pkg*> v;
    for (Pkg* p : inst.versions(x.cp))
        if (matches(cfg, *p, x, nullptr, true)) v.push_back(p);
    if (v.empty()) fail(a.names[0] + " is not installed");
    if (v.size() > 1) fail("several versions are installed; name one with =category/name-version");
    if (a.ask && !confirm("Ready to configure " + v[0]->cpv() + "?")) return 130;
    Job j(ctx, *v[0], Job::InstalledPkg);
    j.properties.insert("interactive");
    j.root = cfg.root;
    j.prepare_dirs();
    j.use_environment(v[0]->dir + "environment.bz2");
    bool ok = j.phase("config");
    j.clean();
    return ok ? 0 : 1;
}

// QUICKPKG_DEFAULT_OPTS and the command line, the last word counts: "--include-config=y", "--include-config y".
static bool quickpkg_wants(const std::string& options, const std::string& name) {
    bool on = false;
    auto w = words(options);
    for (size_t i = 0; i < w.size(); ++i) {
        if (!w[i].starts_with("--" + name)) continue;
        sv v = w[i].substr(name.size() + 2);
        if (v.empty()) v = i + 1 < w.size() ? w[i + 1] : sv("y");
        else if (v[0] == '=') v.remove_prefix(1);
        else continue;
        on = v == "y" || v == "yes" || v == "true";
    }
    return on;
}
// FEATURES=unmerge-backup and downgrade-backup: what goes away is packed first, unless that happened when it was built.
void Session::backup(Pkg& p, const Pkg* next, bool on_host) {
    if (p.dir.empty()) return;
    std::string f = " " + squeeze(cfg.get("FEATURES")) + " ";
    bool down = next && vercmp(next->ver, p.ver) < 0;
    if (f.find(" unmerge-backup ") == std::string::npos && !(down && f.find(" downgrade-backup ") != std::string::npos)) return;
    BinStore here(ctx);
    here.load_local();
    if (here.holds(p.cpv(), std::string(trim(read_file(p.dir + "BUILD_TIME").value_or(""))))) return;
    std::string o = cfg.get("QUICKPKG_DEFAULT_OPTS");
    std::string file = bins.quickpkg(p, quickpkg_wants(o, "include-config"), on_host ? std::string() : cfg.root, quickpkg_wants(o, "include-unmodified-config"));
    std::printf(">>> Kept a copy: %s\n", file.c_str());
    std::fflush(stdout);
}
int Session::quickpkg() {
    need_root();
    std::string o = cfg.get("QUICKPKG_DEFAULT_OPTS") + " " + a.pack_options;
    bool config = quickpkg_wants(o, "include-config"), unmodified = quickpkg_wants(o, "include-unmodified-config");
    for (auto& n : a.names) {
        Atom x = resolve_name(n, true);
        bool any = false;
        for (Pkg* p : inst.versions(x.cp))
            if (matches(cfg, *p, x, nullptr, true)) any = true, std::printf(">>> %s\n", bins.quickpkg(*p, config, cfg.root, unmodified).c_str());
        if (!any) fail(n + " is not installed");
    }
    return 0;
}

int Session::deselect() {
    std::vector<Atom> v;
    for (auto& n : a.names)
        if (n[0] != '@') v.push_back(resolve_name(n, false));
    if (!a.pretend) need_root();
    int n = 0;
    auto edit = [&](std::set<std::string>& w) {
        std::erase_if(w, [&](auto& s) {
            auto x = parse_atom(s);
            bool hit = x && std::any_of(v.begin(), v.end(), [&](auto& y) { return y.cp == x->cp && (y.slot.empty() || y.slot == x->slot); });
            if (hit) ++n, std::printf(">>> Removing %s from \"world\" favorites file...\n", s.c_str());
            return hit;
        });
    };
    if (a.pretend) {
        std::set<std::string> w;
        for (auto& l : cfg.lines(world_file())) w.insert(l);
        edit(w);
    } else edit_world(edit);
    std::string set_file = cfg.host("/var/lib/portage/world_sets"), left;
    bool dropped = false;
    for (auto& l : cfg.lines(set_file)) {
        if (std::find(a.names.begin(), a.names.end(), l) == a.names.end()) {
            left += l + "\n";
            continue;
        }
        dropped = true, ++n;
        std::printf(">>> Removing %s from \"world\" favorites file...\n", l.c_str());
    }
    if (dropped && !a.pretend) {
        write_file(set_file, left, 0644);
        Wanted now;
        for (auto& x : a.names)
            if (x[0] == '@') now.removed.push_back(x);
        describe(now, cfg.root);
    }
    if (!n) std::puts(">>> No matching atoms found in \"world\" favorites file...");
    return 0;
}

int Session::regen() {
    // Repositories without a cache of their own take long, so they come first and all at once.
    std::vector<std::pair<std::string, int>> todo;
    for (size_t r = 0; r < cfg.repos.size(); ++r) {
        if (cfg.repos[r].has_cache) continue;
        std::string base = cfg.repos[r].path + (cfg.repos[r].exheres ? "/packages/" : "/");
        const char* end = cfg.repos[r].exheres ? ".exheres-0" : ".ebuild";
        for (auto& cat : list_dir(base))
            for (auto& pn : list_dir(base + cat))
                for (auto& f : list_dir(base + cat + "/" + pn))
                    if (f.ends_with(end)) todo.emplace_back(base + cat + "/" + pn + "/" + f, int(r));
    }
    ctx.runtime();
    std::atomic<size_t> next{0};
    {
        std::vector<std::jthread> pool;
        for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()) && t < todo.size(); ++t)
            pool.emplace_back([&] {
                for (size_t i; (i = next++) < todo.size();) ctx.metadata(todo[i].first, todo[i].second);
            });
    }
    size_t n = 0;
    for (auto& cat : tree.categories())
        for (auto& pn : tree.names(cat)) n += tree.versions(cat + "/" + pn).size();
    std::printf("%zu ebuilds, %zu without usable metadata\n", n, tree.no_metadata.size());
    for (auto& s : tree.no_metadata) std::printf("  %s\n", s.c_str());
    return tree.no_metadata.empty() ? 0 : 1;
}

// For testing: what this program makes of ebuilds, against the metadata the repository came with.
int Session::check_metadata() {
    size_t step = a.names.empty() ? 1 : std::max(1, std::atoi(a.names[0].c_str())), k = 0;
    std::vector<Pkg*> all;
    for (auto& cat : tree.categories())
        for (auto& pn : tree.names(cat))
            for (Pkg* p : tree.versions(cat + "/" + pn))
                if (cfg.repos[p->repo].has_cache && k++ % step == 0) all.push_back(p);
    ctx.runtime();
    std::atomic<size_t> next{0}, bad{0}, stale{0};
    std::mutex m;
    {
        std::vector<std::jthread> pool;
        for (unsigned t = 0; t < std::max(1u, std::thread::hardware_concurrency()); ++t)
            pool.emplace_back([&] {
                for (size_t i; (i = next++) < all.size();) {
                    auto text = ctx.metadata(cfg.ebuild_path(*all[i]), all[i]->repo, false);
                    std::map<std::string, std::string> x, y;
                    auto fill = [](sv t, auto& to) {
                        each_line(t, [&](sv l) {
                            size_t e = l.find('=');
                            if (e != sv::npos && !l.starts_with("_") && !l.starts_with("INHERIT=")) to[std::string(l.substr(0, e))] = squeeze(l.substr(e + 1));
                        });
                    };
                    if (text) fill(*text, x);
                    if (auto t = read_file(cfg.repos[all[i]->repo].path + "/metadata/md5-cache/" + all[i]->cpv())) fill(*t, y);
                    if (!cache_fresh(read_file(cfg.repos[all[i]->repo].path + "/metadata/md5-cache/" + all[i]->cpv()).value_or(""), cfg.ebuild_path(*all[i]), "",
                                     cfg.eclass_dirs(all[i]->repo))) {
                        ++stale;
                        continue;
                    }
                    if (x == y) continue;
                    ++bad;
                    std::lock_guard g(m);
                    std::printf("%s\n", all[i]->cpv().c_str());
                    for (auto& [n, v] : y)
                        if (x[n] != v) std::printf("  %s\n    tree: %.300s\n    here: %.300s\n", n.c_str(), v.c_str(), x[n].c_str());
                    for (auto& [n, v] : x)
                        if (!y.contains(n) && !v.empty()) std::printf("  %s only here: %.300s\n", n.c_str(), v.c_str());
                }
            });
    }
    std::printf("%zu ebuilds compared, %zu different; %zu had a stale entry\n", all.size() - stale, bad.load(), stale.load());
    return bad ? 1 : 0;
}
} // namespace

Result solve_world(const Config& c, Tree& t, const Installed& i, const Options& o) {
    std::vector<Atom> world;
    Sets{c}.load("world", world);
    Options with = o;
    Base base = Base::read(c);
    if (base.on) base.bind(c, i, with, true);
    return Resolver(c, t, i, with).solve({}, world, world);
}

int emerge_command(const std::vector<std::string>& argv, bool only_pretend) {
    Args a;
    parse(argv, a, only_pretend);
    if (a.action == "help") return std::fputs(usage, stdout), 0;
    if (a.action == "version") return std::puts("alembique 0.4.1"), 0;
    auto roots = [&] {
        for (auto [r, name] : {std::pair{&a.root, "ROOT"}, {&a.conf_root, "PORTAGE_CONFIGROOT"}}) {
            if (const char* e = getenv(name); r->empty() && e && !only_pretend) *r = e;
            if (!r->empty() && (*r)[0] != '/') {
                char* d = getcwd(nullptr, 0);
                *r = (d && *d && d[1] ? std::string(d) : "") + "/" + *r;
                free(d);
            }
            while (r->ends_with("/")) r->pop_back();
        }
    };
    roots();
    using clock = std::chrono::steady_clock;
    auto t0 = clock::now();
    Config::may_lack_repository = a.action == "sync";
    Config cfg(a.conf_root);
    Config::may_lack_repository = false;
    if (!only_pretend && a.conf_root.empty()) { // make.conf may hold favourite options; the command line comes after them
        std::vector<std::string> v;
        each_word(cfg.get("EMERGE_DEFAULT_OPTS"), [&](sv w) { v.emplace_back(w); });
        if (!v.empty()) {
            v.insert(v.end(), argv.begin(), argv.end());
            a = {};
            parse(v, a, only_pretend);
            roots();
        }
    }
    if (!a.no_getbinpkg && !only_pretend && a.conf_root.empty()) // FEATURES=getbinpkg stands for the option
        each_word(cfg.get("FEATURES"), [&](sv w) {
            if (w == "getbinpkg") a.getbinpkg = a.opt.usepkg = true;
        });
    if (a.action == "merge" && !a.bdeps_given && (a.opt.usepkg || !a.bdeps_auto)) a.opt.with_bdeps = false; // as in Portage
    if (a.names.empty() && !a.resume && (a.action == "merge" || a.action == "unmerge" || a.action == "search" || a.action == "quickpkg" || a.action == "deselect"))
        return std::fputs(usage, stderr), 2;
    if (a.color == "n") setenv("NO_COLOR", "1", 1);
    if (a.quiet) setenv("PORTAGE_QUIET", "1", 1);
    Context ctx(cfg);
    auto t1 = clock::now();
    Config there = cfg;
    there.root = a.root;
    Installed inst(there);
    std::optional<Installed> tools;
    if (a.root != a.conf_root) tools.emplace(cfg);
    auto t2 = clock::now();
    if (a.timing) {
        auto ms = [](auto x, auto y) { return std::chrono::duration<double, std::milli>(y - x).count(); };
        std::fprintf(stderr, "config %.1f ms, installed %.1f ms (%zu)\n", ms(t0, t1), ms(t1, t2), inst.all.size());
    }
    Tree tree(cfg);
    if (cfg.conf_root.empty() && a.action != "check-metadata") tree.generate = [&](const std::string& e, int r) { return ctx.metadata(e, r); };
    Session s{a, there, ctx, inst, tools ? *tools : inst, tree};
    s.merger.tell = [&](auto& cpv, auto& lines) { s.elog.add(cpv, lines); };
    s.host_merger.tell = [&](auto& cpv, auto& lines) { s.host_elog.add(cpv, lines); };
    if (a.action == "merge") return s.merge();
    if (a.action == "unmerge") return s.unmerge();
    if (a.action == "explain") {
        std::vector<Atom> what, wanted, system;
        if (a.names.empty()) return std::fputs("alm why ATOM...\n", stderr), 2;
        for (auto& n : a.names) what.push_back(s.resolve_name(n, true));
        s.sets.load("selected", wanted);
        return explain(there, tree, inst, what, wanted, there.system_set);
    }
    if (a.action == "depclean") return s.depclean(false);
    if (a.action == "prune") return s.depclean(true);
    if (a.action == "search") return s.search();
    if (a.action == "info") return s.info();
    if (a.action == "config") return s.config();
    if (a.action == "quickpkg") return s.quickpkg();
    if (a.action == "deselect") return s.deselect();
    if (a.action == "regen") return s.regen();
    if (a.action == "check-metadata") return s.check_metadata();
    if (a.action == "check-news") return tell_about_news(ctx, inst), 0;
    if (a.action == "list-sets") {
        std::puts("preserved-rebuild\nprofile\nselected\nsystem\nworld");
        for (auto& n : list_dir(cfg.conf("/etc/portage/sets"))) std::puts(n.c_str());
        return 0;
    }
    s.need_root();
    if (a.action == "env-update") return s.merger.env_update(true), 0;
    if (a.action == "fixpackages") return apply_moves(there, inst), 0;
    if (a.action == "sync") {
        int r = sync_repos(ctx, a.names);
        Config now("");
        Installed again(now);
        apply_moves(now, again);
        Tree fresh(now);
        Context c2(now);
        tell_about_news(c2, again);
        fresh.generate = [&](const std::string& e, int k) { return c2.metadata(e, k); };
        for (auto& repo : now.repos) // overlays without a cache get theirs now, not at the next plan
            if (!repo.has_cache)
                for (auto& cat : fresh.categories())
                    if (is_dir(repo.path + "/" + cat))
                        for (auto& pn : list_dir(repo.path + "/" + cat)) fresh.versions(cat + "/" + pn);
        return r;
    }
    return 2;
}
} // namespace rp
