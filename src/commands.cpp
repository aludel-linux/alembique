// The small programs behind ebuilds: version comparison, questions about installed packages,
// and "ebuild FILE PHASE..." for working on one ebuild.
#include "commands.hpp"
#include "elog.hpp"

#include "binpkg.hpp"
#include "json.hpp"
#include "resolver.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <regex>
#include <set>
#include <signal.h>
#include <unistd.h>

namespace rp {
int version_command(const std::vector<std::string>& a) {
    if (a.size() != 3 || !valid_version(a[0]) || !valid_version(a[2])) return 2;
    int c = vercmp(a[0], a[2]);
    const std::string& op = a[1];
    bool r = op == "-eq" ? c == 0 : op == "-ne" ? c != 0 : op == "-lt" ? c < 0 : op == "-le" ? c <= 0 : op == "-gt" ? c > 0 : c >= 0;
    return r ? 0 : 1;
}

// Reads only the packages the atom names: ebuilds ask this many times.
int query_command(const std::vector<std::string>& given) {
    auto a = given;
    if (const char* f = getenv("__RP_FORMAT"); f && !std::strcmp(f, "exheres") && a.size() == 3) {
        exheres::Target t;
        t.chost = getenv("CHOST") ? getenv("CHOST") : "";
        const char* l = getenv("__RP_LAYOUT");
        t.gentoo = !l || std::strcmp(l, "cross");
        exheres::add_names(t, exheres::name_table());
        auto any = exheres::atoms(a[2], t);
        unsetenv("__RP_FORMAT");
        if (any.empty()) return 0; // part of every system
        for (auto& all : any) {
            bool ok = true;
            for (size_t i = all.size(); i-- > 0 && ok;) ok = !query_command({i ? "has_version" : a[0], a[1], all[i]});
            if (ok) return 0;
        }
        return 1;
    }
    if (a.size() != 3) return 2;
    auto atom = parse_atom(a[2]);
    if (!atom || atom->blocker) return 2;
    StrSet asking;
    if (const char* f = getenv("USE")) each_word(f, [&](sv w) { asking.emplace(w); });
    std::string root = a[1];
    while (root.ends_with("/")) root.pop_back();
    size_t s = atom->cp.find('/');
    std::string cat = atom->cp.substr(0, s), best;
    for (auto& pf : list_dir(root + "/var/db/pkg/" + cat)) {
        auto pv = split_pf(pf);
        if (!pv || pv->first != sv(atom->cp).substr(s + 1) || !atom->matches_version(pv->second)) continue;
        std::string dir = root + "/var/db/pkg/" + cat + "/" + pf + "/";
        auto get = [&](const char* k) { return std::string(trim(read_file(dir + k).value_or(""))); };
        std::string slot = get("SLOT"), sub = slot;
        if (size_t x = slot.find('/'); x != std::string::npos) sub = slot.substr(x + 1), slot.resize(x);
        if (!atom->matches_slot(slot, sub)) continue;
        if (!atom->repo.empty() && atom->repo != get("repository")) continue;
        if (!atom->use.empty()) {
            StrSet on, iuse;
            each_word(get("USE"), [&](sv w) { on.emplace(w); });
            for (const char* k : {"IUSE", "IUSE_EFFECTIVE"})
                each_word(get(k), [&](sv w) { iuse.emplace(w[0] == '+' || w[0] == '-' ? w.substr(1) : w); });
            bool ok = true;
            for (auto& u : atom->use) {
                // [f?] and the like speak about the flags of the package that asks.
                bool mine = asking.contains(u.flag), v = on.contains(u.flag), want = u.kind == UseDep::On;
                if (!iuse.contains(u.flag)) {
                    if (!u.dflt) ok = false;
                    v = u.dflt == '+';
                }
                switch (u.kind) {
                case UseDep::On:
                case UseDep::Off: break;
                case UseDep::IfOn: want = mine ? true : v; break;
                case UseDep::IfOff: want = mine ? v : false; break;
                case UseDep::Same: want = mine; break;
                case UseDep::Opposite: want = !mine; break;
                }
                ok = ok && v == want;
            }
            if (!ok) continue;
        }
        if (best.empty() || vercmp(pv->second, best) > 0) best = pv->second;
    }
    if (best.empty()) return a[0] == "best_version" ? (std::puts(""), 1) : 1;
    if (a[0] == "best_version") std::puts((atom->cp + "-" + best).c_str());
    return 0;
}

namespace {
const char* const portageq_usage = R"(portageq COMMAND [arguments]     EROOT is / nearly always
  has_version EROOT ATOM            best_version EROOT ATOM           mass_best_version EROOT ATOM...
  best_visible EROOT [ebuild|binary|installed] ATOM                   mass_best_visible EROOT [TYPE] ATOM...
  all_best_visible EROOT            match EROOT ATOM                  expand_virtual EROOT ATOM
  metadata EROOT TYPE PACKAGE KEY...                                  contents EROOT PACKAGE
  owners EROOT FILE...              is_protected EROOT FILE           filter_protected EROOT < names
  list_preserved_libs EROOT         jobs [--json]
  get_repos EROOT                   get_repo_path EROOT REPO...       repos_config EROOT
  master_repos EROOT REPO...        available_eclasses EROOT REPO...
  eclass_path EROOT REPO ECLASS...  license_path EROOT REPO LICENSE...
  envvar [-v] NAME...  (NAME* for several)
  config_protect  config_protect_mask  distdir  pkgdir  portdir  portdir_overlay  vdb_path  gentoo_mirrors  colormap
  pquery [--no-filters] [--repo NAME] [--maintainer-email LIST] [--no-regex] [--orphaned] [-n|--no-version] [ATOM...]
)";

// With wildcards, too.
bool fits(const Config& cfg, const Pkg& p, const Atom& a, bool with_use) {
    if (!a.wildcard) return p.cp == a.cp && matches(cfg, p, a, nullptr, with_use);
    return a.matches_cp(p.cp) && a.matches_version(p.ver) && a.matches_slot(p.slot, p.subslot) && (a.repo.empty() || a.repo == cfg.repo_name(p));
}
std::string shell_quote(const std::string& s) {
    if (!s.empty() && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789@%+=:,./-_") == std::string::npos) return s;
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\"'\"'") : std::string(1, c);
    return r + "'";
}

int repos_config(const Config& cfg) {
    static const std::vector<std::pair<const char*, const char*>> plain{ // key and what it is when nobody set it
        {"aliases", nullptr}, {"auto-sync", "yes"}, {"clone-depth", nullptr}, {"eclass-overrides", nullptr}, {"force", nullptr}, {"format", nullptr},
        {"location", nullptr}, {"main-repo", nullptr}, {"masters", nullptr}, {"priority", nullptr}, {"strict-misc-digests", "true"},
        {"sync-allow-hardlinks", "true"}, {"sync-depth", nullptr}, {"sync-hooks-only-on-change", "false"}, {"sync-openpgp-key-package", nullptr},
        {"sync-openpgp-key-path", nullptr}, {"sync-openpgp-key-refresh", "true"}, {"sync-openpgp-key-refresh-retry-count", nullptr},
        {"sync-openpgp-key-refresh-retry-delay-exp-base", nullptr}, {"sync-openpgp-key-refresh-retry-delay-max", nullptr},
        {"sync-openpgp-key-refresh-retry-delay-mult", nullptr}, {"sync-openpgp-key-refresh-retry-overall-timeout", nullptr},
        {"sync-openpgp-keyserver", nullptr}, {"sync-rcu", "false"}, {"sync-rcu-spare-snapshots", nullptr}, {"sync-rcu-store-dir", nullptr},
        {"sync-rcu-ttl-days", nullptr}, {"sync-type", nullptr}, {"sync-umask", nullptr}, {"sync-uri", nullptr}, {"sync-user", nullptr},
        {"usepkg-exclude", nullptr}, {"usepkg-include", nullptr}, {"volatile", "true"}};
    bool first = true;
    auto section = [&](const std::string& name, std::map<std::string, std::string> v) {
        std::printf("%s[%s]\n", first ? "" : "\n", name.c_str());
        first = false;
        std::string type = v["sync-type"];
        if (type.empty()) v.erase("sync-type");
        for (auto& [k, other] : plain) {
            auto it = v.find(k);
            if (it == v.end() && !other) continue;
            std::string x = it == v.end() ? other : it->second;
            if (it != v.end()) v.erase(it);
            if (other && sv(k) != "auto-sync" && sv(k) != "sync-openpgp-key-refresh")
                x = x == "true" || x == "yes" || x == "1" || x == "on" || x == "True" ? "true" : "false";
            std::printf("%s = %s\n", k, x.c_str());
        }
        for (auto& [k, x] : v) // what belongs to the way it is synced
            if (!type.empty() && k.starts_with("sync-" + type + "-")) std::printf("%s = %s\n", k.c_str(), x.c_str());
    };
    section("DEFAULT", cfg.repo_defaults);
    std::map<std::string, std::map<std::string, std::string>> all;
    for (auto* l : {&cfg.repos, &cfg.absent})
        for (auto& r : *l) {
        auto v = r.opts;
        v.erase("main-repo");
        std::string m;
        for (int k : r.masters) m += (m.empty() ? "" : " ") + cfg.repos[k].name;
        if (l == &cfg.absent && cfg.main_repo >= 0) m = cfg.repos[cfg.main_repo].name;
        v["masters"] = m, v["location"] = r.sys_path;
        for (const char* k : {"usepkg-exclude", "usepkg-include"}) v.try_emplace(k, "");
        if (r.priority) v["priority"] = std::to_string(r.priority);
        all[r.name] = v;
    }
    for (auto& [n, v] : all) section(n, v);
    return 0;
}

// Running programs publish what they do in /run/portage/emerge-PID.json.
int show_jobs(bool raw) {
    std::vector<Json> all;
    for (auto& f : list_dir("/run/portage")) {
        if (!f.starts_with("emerge-") || !f.ends_with(".json")) continue;
        int pid = std::atoi(f.c_str() + 7);
        if (pid <= 0 || (kill(pid, 0) && errno == ESRCH)) continue;
        auto t = read_file("/run/portage/" + f);
        if (auto j = t ? Json::parse(*t) : std::nullopt; j && j->members["emerge_pid"].text == std::to_string(pid)) all.push_back(*j);
    }
    if (raw) return std::puts(Json::array(all).dump().c_str()), 0;
    if (all.empty()) return std::fputs("Nothing to report. Status is published only with FEATURES=\"observability\".\n", stderr), 0;
    for (auto& j : all) {
        auto& n = j.members["jobs"].members;
        std::printf("emerge[%s]: %s running, %s/%s done, %s failed\n", j.members["emerge_pid"].text.c_str(), n["running"].text.c_str(),
                    n["completed"].text.c_str(), n["total"].text.c_str(), n["failed"].text.c_str());
        for (auto& t : j.members["tasks"].items) {
            auto& m = t.members;
            std::string s = m["elapsed"].text, phase = m["phase"].kind == Json::String ? m["phase"].text : m["kind"].text;
            if (m["start_time"].kind == Json::Number) s = std::to_string(long(std::time(nullptr) - std::atof(m["start_time"].text.c_str())));
            std::printf("  %-45s %-10s %7s\n", m["cpv"].text.c_str(), phase.c_str(), (s.substr(0, s.find('.')) + "s").c_str());
        }
    }
    return 0;
}

// What stands behind a virtual, as far as it is installed.
void expand_virtual(const Config& cfg, const Installed& inst, const Atom& a, std::set<std::string>& out, std::set<Pkg*>& seen) {
    Pkg* v = nullptr;
    if (a.cp.starts_with("virtual/") && !a.blocker)
        for (Pkg* p : inst.versions(a.cp))
            if (!v && matches(cfg, *p, a, nullptr, true)) v = p;
    if (!v) {
        if (!a.blocker) out.insert(a.str());
        return;
    }
    if (!seen.insert(v).second) return;
    Dep d = parse_dep(v->dep_text[RDEPEND]);
    auto here = [&](const Atom& x) {
        for (Pkg* p : inst.versions(x.cp))
            if (matches(cfg, *p, x, v, true)) return true;
        return false;
    };
    std::function<bool(uint32_t)> met = [&](uint32_t i) {
        auto& n = d.nodes[i];
        if (n.kind == DepNode::Leaf) return d.atoms[n.atom].blocker || here(d.atoms[n.atom]);
        if ((n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) && flag_on(cfg, *v, n.text) != (n.kind == DepNode::IfUse)) return true;
        bool all = true, any = false;
        children(d, i, [&](uint32_t k) { met(k) ? any = true : all = false; });
        return n.kind == DepNode::AnyOf ? any : all;
    };
    std::function<void(uint32_t)> go = [&](uint32_t i) {
        auto& n = d.nodes[i];
        if (n.kind == DepNode::Leaf) {
            Atom x = d.atoms[n.atom];
            std::vector<UseDep> use;
            for (auto& u : x.use)
                if (auto w = wanted(cfg, u, v)) use.push_back({u.flag, *w ? UseDep::On : UseDep::Off, u.dflt});
            x.use = use;
            return expand_virtual(cfg, inst, x, out, seen);
        }
        if ((n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) && flag_on(cfg, *v, n.text) != (n.kind == DepNode::IfUse)) return;
        if (n.kind != DepNode::AnyOf) return children(d, i, go);
        uint32_t pick = 0, first = 0;
        children(d, i, [&](uint32_t k) {
            if (!first) first = k;
            if (!pick && met(k)) pick = k;
        });
        if (pick || first) go(pick ? pick : first);
    };
    go(0);
}

int pquery(const Config& cfg, Tree& tree, const std::vector<std::string>& args) {
    bool filters = true, collapse = false, regex = true, orphaned = false;
    std::string repo, mails;
    std::vector<Atom> atoms;
    bool everything = false;
    for (size_t i = 0; i < args.size(); ++i) {
        std::string a = args[i], v;
        size_t e = a.starts_with("--") ? a.find('=') : std::string::npos;
        if (e != std::string::npos) v = a.substr(e + 1), a.resize(e);
        auto get = [&] {
            if (e == std::string::npos && i + 1 < args.size()) v = args[++i];
            else if (e == std::string::npos) fail(a + " needs a value");
            return v;
        };
        if (a == "--no-filters") filters = false;
        else if (a == "-n" || a == "--no-version") collapse = true;
        else if (a == "--no-regex") regex = false;
        else if (a == "--orphaned") orphaned = true;
        else if (a == "--repo") repo = get();
        else if (a == "--maintainer-email") mails += (mails.empty() ? "" : ",") + get();
        else if (a[0] == '-') fail("unknown option " + a);
        else {
            auto x = parse_atom(a.substr(0, a.find(':')).find('/') == std::string::npos ? a.substr(0, a.find_first_not_of("<>=~")) + "*/" + a.substr(a.find_first_not_of("<>=~")) : a, true);
            if (!x) return std::fprintf(stderr, "ERROR: Invalid atom: '%s'\n", a.c_str()), 2;
            everything = everything || (x->cp == "*/*" && x->op == Atom::Any && x->slot.empty() && x->repo.empty());
            atoms.push_back(*x);
        }
    }
    if (everything) atoms.clear();
    if (!repo.empty() && cfg.repo_index(repo) < 0) fail("no such repository: " + repo);
    std::vector<std::regex> who;
    for (size_t i = 0; i < mails.size();) {
        size_t e = std::min(mails.find(',', i), mails.size());
        std::string m = mails.substr(i, e - i);
        if (!regex) m = std::regex_replace(m, std::regex(R"([.^$|()\[\]{}*+?\\])"), R"(\$&)");
        try {
            who.emplace_back(m, std::regex::icase);
        } catch (const std::regex_error&) {
            fail("not a valid pattern: " + m);
        }
        i = e + 1;
    }
    auto maintained = [&](const std::string& file) {
        if (who.empty() && !orphaned) return true;
        auto t = read_file(file);
        if (!t) return false;
        std::string x = std::move(*t);
        for (size_t a; (a = x.find("<!--")) != std::string::npos;) x.erase(a, x.find("-->", a) == std::string::npos ? x.npos : x.find("-->", a) + 3 - a);
        for (size_t a; (a = x.find("<upstream")) != std::string::npos;) // the people there do not maintain the package
            x.erase(a, x.find("</upstream>", a) == std::string::npos ? x.npos : x.find("</upstream>", a) + 11 - a);
        bool any = false, hit = false;
        for (size_t a = 0; (a = x.find("<maintainer", a)) != std::string::npos;) {
            size_t e = std::min(x.find("</maintainer>", a), x.size());
            any = true;
            std::string one = x.substr(a, e - a);
            for (size_t m = 0; (m = one.find("<email>", m)) != std::string::npos; m += 7) {
                std::string mail(trim(sv(one).substr(m + 7, one.find("</email>", m) - m - 7)));
                for (auto& r : who) hit = hit || std::regex_match(mail, r);
            }
            a = e;
        }
        return (who.empty() || hit) && (!orphaned || !any);
    };
    for (auto& cat : tree.categories()) {
        if (!atoms.empty() && std::none_of(atoms.begin(), atoms.end(), [&](auto& a) { return glob_match(sv(a.cp).substr(0, a.cp.find('/')), cat); })) continue;
        for (auto& pn : tree.names(cat)) {
            std::string cp = cat + "/" + pn;
            if (!atoms.empty() && std::none_of(atoms.begin(), atoms.end(), [&](auto& a) { return a.wildcard ? a.matches_cp(cp) : a.cp == cp; })) continue;
            std::vector<std::string> found;
            std::map<int, bool> ok;
            for (Pkg* p : tree.versions(cp)) {
                if (!repo.empty() && cfg.repo_name(*p) != repo) continue;
                if (!atoms.empty() && std::none_of(atoms.begin(), atoms.end(), [&](auto& a) { return fits(cfg, *p, a, false); })) continue;
                if (filters && !cfg.is_visible(*p)) continue;
                auto [it, fresh] = ok.try_emplace(p->repo, false);
                if (fresh) it->second = maintained(cfg.repos[p->repo].path + "/" + cp + "/metadata.xml");
                if (it->second && (found.empty() || found.back() != p->cpv())) found.push_back(p->cpv());
            }
            if (found.empty()) continue;
            if (collapse) std::puts(cp.c_str());
            else
                for (size_t i = found.size(); i-- > 0;) std::puts(found[i].c_str());
        }
    }
    return 0;
}
} // namespace

int portageq_command(const std::vector<std::string>& a) {
    if (a.empty() || a[0] == "--help" || a[0] == "-h" || a[0] == "help") return std::fputs(portageq_usage, a.empty() ? stderr : stdout), a.empty() ? 2 : 0;
    const std::string& c = a[0];
    std::vector<std::string> rest(a.begin() + 1, a.end());
    if (c == "has_version" || c == "best_version") return rest.size() == 2 ? query_command({c, rest[0], rest[1]}) : 2;
    static const std::map<std::string, size_t> least{ // arguments that cannot be missing
        {"mass_best_version", 2}, {"best_visible", 2}, {"mass_best_visible", 2}, {"all_best_visible", 1}, {"match", 2}, {"expand_virtual", 2},
        {"metadata", 4}, {"contents", 2}, {"owners", 2}, {"is_protected", 2}, {"filter_protected", 1}, {"list_preserved_libs", 1}, {"get_repos", 1},
        {"get_repo_path", 2}, {"repos_config", 1}, {"repositories_configuration", 1}, {"master_repos", 2}, {"master_repositories", 2},
        {"available_eclasses", 2}, {"eclass_path", 3}, {"license_path", 3}, {"envvar", 1}};
    if (auto it = least.find(c); it != least.end() && rest.size() < it->second) return std::fprintf(stderr, "portageq %s: arguments are missing\n", c.c_str()), 2;
    if (c == "jobs") return show_jobs(!rest.empty() && rest[0] == "--json");
    const char* cr = getenv("PORTAGE_CONFIGROOT");
    std::string conf = cr ? cr : "";
    while (conf.ends_with("/")) conf.pop_back();
    if (c == "eroot") return std::puts((conf + "/").c_str()), 0;
    if (c == "colormap") return 0;
    Config cfg(conf);
    std::string root = conf; // the system that is asked about
    if (least.contains(c) && c != "envvar") {
        root = rest[0];
        while (root.ends_with("/")) root.pop_back();
        cfg.root = root;
    }
    auto at = [&](size_t i) { return i < rest.size() ? rest[i] : std::string(); };
    if (c == "envvar") {
        bool v = at(0) == "-v";
        int bad = 0;
        for (size_t i = v; i < rest.size(); ++i) {
            std::vector<std::string> keys{rest[i]};
            if (rest[i].ends_with("*")) {
                keys.clear();
                for (auto& [k, x] : cfg.vars)
                    if (k.starts_with(sv(rest[i]).substr(0, rest[i].size() - 1))) keys.push_back(k);
                std::sort(keys.begin(), keys.end());
            }
            for (auto& k : keys) {
                if (!cfg.vars.contains(k)) bad = 1;
                std::puts((v ? k + "=" + shell_quote(cfg.get(k)) : cfg.get(k)).c_str());
            }
        }
        return bad;
    }
    if (c == "distdir" || c == "pkgdir") return std::puts(cfg.get(c == "distdir" ? "DISTDIR" : "PKGDIR").c_str()), 0;
    if (c == "vdb_path") return std::puts((root + "/var/db/pkg").c_str()), 0;
    if (c == "gentoo_mirrors") return std::puts(cfg.get("GENTOO_MIRRORS").c_str()), 0;
    if (c == "config_protect" || c == "config_protect_mask") return std::puts(cfg.get(c == "config_protect" ? "CONFIG_PROTECT" : "CONFIG_PROTECT_MASK").c_str()), 0;
    if (c == "portdir") return std::puts(cfg.repos[cfg.main_repo].sys_path.c_str()), 0;
    std::vector<std::pair<int, std::string>> order;
    for (auto* l : {&cfg.repos, &cfg.absent})
        for (auto& r : *l) order.emplace_back(r.priority, r.name);
    std::sort(order.rbegin(), order.rend());
    if (c == "get_repos") {
        std::string s;
        for (auto& [pr, n] : order) s += (s.empty() ? "" : " ") + n;
        return std::puts(s.c_str()), 0;
    }
    if (c == "portdir_overlay") {
        std::string s;
        for (size_t i = order.size(); i-- > 0;)
            if (int k = cfg.repo_index(order[i].second); k >= 0 && k != cfg.main_repo) s += (s.empty() ? "" : " ") + shell_quote(cfg.repos[k].sys_path);
        return std::puts(s.c_str()), 0;
    }
    if (c == "repos_config" || c == "repositories_configuration") return repos_config(cfg);
    if (c == "get_repo_path" || c == "master_repos" || c == "master_repositories" || c == "available_eclasses") {
        for (size_t i = 1; i < rest.size(); ++i) {
            int k = cfg.repo_index(rest[i]);
            if (k < 0) return std::puts(""), 1;
            std::string s = c == "get_repo_path" ? cfg.repos[k].sys_path : "";
            if (c[0] == 'm')
                for (int m : cfg.repos[k].masters) s += (s.empty() ? "" : " ") + cfg.repos[m].name;
            if (c[0] == 'a') {
                std::set<std::string> v;
                for (auto& d : cfg.eclass_dirs(k))
                    for (auto& f : list_dir(d))
                        if (f.ends_with(".eclass")) v.insert(f.substr(0, f.size() - 7));
                for (auto& x : v) s += (s.empty() ? "" : " ") + x;
            }
            std::puts(s.c_str());
        }
        return 0;
    }
    if (c == "eclass_path" || c == "license_path") {
        int k = cfg.repo_index(at(1)), bad = 0;
        if (k < 0) return std::puts(""), 1;
        std::vector<std::string> dirs = cfg.eclass_dirs(k);
        if (c == "license_path") {
            dirs = {cfg.repos[k].path + "/licenses"};
            for (size_t i = cfg.repos[k].masters.size(); i-- > 0;) dirs.push_back(cfg.repos[cfg.repos[k].masters[i]].path + "/licenses");
        }
        for (size_t i = 2; i < rest.size(); ++i) {
            std::string f;
            for (auto& d : dirs)
                if (std::string x = d + "/" + rest[i] + (c == "eclass_path" ? ".eclass" : ""); f.empty() && !access(x.c_str(), F_OK)) f = x;
            bad = bad || f.empty();
            std::puts(f.c_str());
        }
        return bad;
    }
    if (c == "is_protected" || c == "filter_protected") {
        Protect p(root, cfg.get("CONFIG_PROTECT"), cfg.get("CONFIG_PROTECT_MASK"));
        if (c == "is_protected") return p.covers(at(1)) ? 0 : 1;
        std::string l;
        int bad = 0;
        for (int ch; (ch = std::getchar()) != EOF || !l.empty();) {
            if (ch != '\n' && ch != EOF) {
                l += char(ch);
                continue;
            }
            if (!l.starts_with(root + "/")) std::fputs("ERROR: file paths must begin with <eroot>!\n", stderr), bad = 2;
            else if (p.covers(l)) std::puts(l.c_str());
            l.clear();
        }
        return bad;
    }
    Context ctx(cfg);
    Tree tree(cfg);
    tree.generate = [&](const std::string& e, int r) { return ctx.metadata(e, r); };
    if (c == "pquery") return pquery(cfg, tree, rest);
    if (c == "all_best_visible") {
        for (auto& cat : tree.categories())
            for (auto& pn : tree.names(cat))
                for (Pkg* p : tree.versions(cat + "/" + pn))
                    if (cfg.is_visible(*p)) {
                        std::puts(p->cpv().c_str());
                        break;
                    }
        return 0;
    }
    if (c == "list_preserved_libs") {
        PreservedLibs reg(cfg);
        std::map<std::string, std::vector<std::string>> v;
        for (auto& [k, r] : reg.recs)
            if (!r.paths.empty()) v[r.cpv] = r.paths;
        for (auto& [k, p] : v) {
            std::string s = k;
            for (auto& x : p) s += " " + x;
            std::puts(s.c_str());
        }
        return v.empty();
    }
    Installed inst(cfg);
    // The versions of a package, highest first, from one of the three places.
    BinStore bins(ctx);
    bool bins_read = false;
    std::deque<Pkg> pool;
    auto versions = [&](const std::string& kind, sv cp) -> std::vector<Pkg*> {
        if (kind == "installed") return inst.versions(cp);
        if (kind == "ebuild") return tree.versions(cp);
        if (!bins_read) bins.load_local(), bins_read = true;
        std::vector<Pkg*> v;
        for (auto& p : bins.all_of(cp)) v.push_back(&pool.emplace_back(std::move(p)));
        return v;
    };
    auto is_kind = [](const std::string& k) { return k == "ebuild" || k == "binary" || k == "installed"; };
    if (c == "best_visible" || c == "mass_best_visible" || c == "mass_best_version") {
        size_t i = 1;
        std::string kind = c == "mass_best_version" ? "installed" : "ebuild";
        if (c != "mass_best_version" && is_kind(at(1))) kind = at(1), ++i;
        auto best = [&](const std::string& s) -> std::string {
            auto atom = parse_atom(s);
            if (!atom) return "";
            for (Pkg* p : versions(kind, atom->cp))
                if (matches(cfg, *p, *atom, nullptr, kind != "ebuild") && (kind == "installed" || cfg.is_visible(*p))) return p->cpv();
            return "";
        };
        if (c != "best_visible") {
            for (; i < rest.size(); ++i) std::puts((rest[i] + ":" + best(rest[i])).c_str());
            return 0;
        }
        std::string b = best(at(i));
        std::puts(b.c_str());
        return b.empty();
    }
    if (c == "match") {
        auto atom = parse_atom(at(1).empty() ? "*/*" : at(1), true);
        std::vector<std::string> found;
        if (!atom || (!atom->wildcard && atom->cp.find('/') == std::string::npos)) { // no category
            std::set<std::string> cps;
            size_t k = at(1).find_first_not_of("<>=~");
            auto any = k == std::string::npos ? std::nullopt : parse_atom(at(1).substr(0, k) + "*/" + at(1).substr(k), true);
            if (!any) return std::fprintf(stderr, "portageq: not a valid atom: %s\n", at(1).c_str()), 1;
            for (Pkg* p : inst.all)
                if (any->matches_cp(p->cp)) cps.emplace(p->cp);
            if (cps.size() > 1) return std::fprintf(stderr, "portageq: %s is ambiguous\n", at(1).c_str()), 1;
            if (cps.empty()) return 0;
            any->cp = *cps.begin(), any->wildcard = false;
            atom = any;
        }
        if (atom->wildcard) {
            for (Pkg* p : inst.all)
                if (fits(cfg, *p, *atom, true)) found.push_back(p->cpv());
            std::sort(found.begin(), found.end());
        } else {
            for (Pkg* p : inst.versions(atom->cp))
                if (fits(cfg, *p, *atom, true)) found.insert(found.begin(), p->cpv());
        }
        for (auto& x : found) std::puts(x.c_str());
        return 0;
    }
    if (c == "expand_virtual") {
        auto atom = parse_atom(at(1));
        if (!atom) return std::fprintf(stderr, "ERROR: Invalid atom: '%s'\n", at(1).c_str()), 2;
        std::set<std::string> out;
        std::set<Pkg*> seen;
        expand_virtual(cfg, inst, *atom, out, seen);
        for (auto& x : out) std::puts(x.c_str());
        return 0;
    }
    if (c == "contents") {
        std::string dir = root + "/var/db/pkg/" + at(1);
        if (!is_dir(dir)) return std::fprintf(stderr, "Package not found: '%s'\n", at(1).c_str()), 1;
        for (auto& [p, e] : read_contents(dir + "/CONTENTS")) std::puts((root + p).c_str());
        return 0;
    }
    if (c == "metadata") {
        if (!is_kind(at(1))) return std::fprintf(stderr, "Unrecognized package type: '%s'\n", at(1).c_str()), 1;
        auto x = parse_atom("=" + at(2));
        Pkg* p = nullptr;
        if (x)
            for (Pkg* q : versions(at(1), x->cp))
                if (!p && q->ver == x->version && (x->repo.empty() || x->repo == cfg.repo_name(*q))) p = q;
        if (!p) return std::fprintf(stderr, "Package not found: '%s'\n", at(2).c_str()), 1;
        for (size_t i = 3; i < rest.size(); ++i)
            std::puts(at(1) == "installed" ? std::string(trim(read_file(p->dir + rest[i]).value_or(""))).c_str() : std::string(p->meta(rest[i])).c_str());
        return 0;
    }
    if (c == "owners") {
        std::vector<std::string> paths, names;
        std::set<std::string> lost;
        for (size_t i = 1; i < rest.size(); ++i) {
            std::string f = rest[i];
            lost.insert(f);
            if (f.find('/') == std::string::npos) {
                names.push_back(f);
                continue;
            }
            if (f[0] != '/') {
                char* d = getcwd(nullptr, 0);
                lost.erase(f), f = std::string(d ? d : "") + "/" + f, lost.insert(f);
                free(d);
            }
            if (!f.starts_with(root + "/")) return std::fputs("ERROR: file paths must begin with <eroot>!\n", stderr), 2;
            paths.push_back(f.substr(root.size()));
        }
        std::map<std::string, std::set<std::string>> found;
        Merger m(ctx, inst);
        for (auto& [p, f] : m.owners(paths)) found[p->cpv()].insert(root + f), lost.erase(root + f);
        if (!names.empty())
            for (Pkg* p : inst.all)
                for (auto& [f, e] : read_contents(p->dir + "CONTENTS"))
                    if (sv b = sv(f).substr(f.rfind('/') + 1); std::find(names.begin(), names.end(), b) != names.end())
                        found[p->cpv()].insert(root + f), lost.erase(std::string(b));
        for (auto& [p, v] : found) {
            std::puts(p.c_str());
            for (auto& f : v) std::printf("\t%s\n", f.c_str());
        }
        if (!lost.empty()) std::fputs("None of the installed packages claim these files:\n", stderr);
        for (auto& f : lost) std::fprintf(stderr, "\t%s\n", f.c_str());
        return found.empty();
    }
    std::fprintf(stderr, "portageq: unknown command %s\n", c.c_str());
    return 2;
}

int ebuild_command(const std::vector<std::string>& a) {
    if (a.size() < 2) return std::fputs("ebuild FILE clean|fetch|digest|depend|pretend|setup|unpack|prepare|configure|compile|test|install|package|qmerge|merge|unmerge|config|info...\n", stderr), 2;
    std::string file = real_path(a[0]);
    if (file.empty() || !file.ends_with(".ebuild")) fail("no such ebuild: " + a[0]);
    Config cfg("");
    Context ctx(cfg);
    Installed inst(cfg);
    std::string pf = base_name(file), pkg_dir = dir_name(file), cat = base_name(dir_name(pkg_dir)), top = dir_name(dir_name(pkg_dir));
    pf.resize(pf.size() - 7);
    auto pv = split_pf(pf);
    if (!pv) fail("not a valid name: " + pf);
    int repo = -1;
    for (size_t i = 0; i < cfg.repos.size(); ++i)
        if (real_path(cfg.repos[i].path) == top) repo = i;
    if (repo < 0) fail(top + " is not a configured repository");
    Tree tree(cfg);
    tree.generate = [&](const std::string& e, int r) { return ctx.metadata(e, r); };
    Pkg* p = nullptr;
    for (Pkg* q : tree.versions(cat + "/" + std::string(pv->first)))
        if (q->ver == pv->second && q->repo == repo) p = q;
    if (!p) fail("the ebuild gives no metadata");
    Fetcher fetcher(ctx);
    static const std::vector<std::string> order{"setup", "unpack", "prepare", "configure", "compile", "test", "install"};
    Elog elog(ctx);
    Job j(ctx, *p, Job::Source);
    j.installed = &inst;
    for (size_t i = 1; i < a.size(); ++i) {
        const std::string& c = a[i];
        auto done = [&](const std::string& ph) { return j.dir + "/.done-" + ph; };
        auto upto = [&](const std::string& last) {
            if (!exists(j.dir + "/build-info")) j.prepare_dirs();
            for (auto& ph : order) {
                if (!exists(done(ph)) && !(ph == "test" && (!j.has("test") || j.restrict.contains(sv("test"))))) {
                    if (ph == "setup" && !fetcher.fetch(j)) return false;
                    if (ph == "install" ? !j.install() : !j.phase(ph)) return false;
                    write_file(done(ph), "", 0644);
                }
                if (ph == last) return true;
            }
            return true;
        };
        bool ok = true;
        if (c == "clean") j.clean();
        else if (c == "depend") {
            auto m = ctx.metadata(file, repo);
            if (m) std::fputs(m->c_str(), stdout);
            ok = m.has_value();
        } else if (c == "fetch") {
            if (!exists(j.dir)) j.prepare_dirs();
            ok = fetcher.fetch(j);
        } else if (c == "digest" || c == "manifest") {
            std::string why;
            j.features.insert("digest");
            if (!exists(j.dir)) j.prepare_dirs();
            ok = fetcher.fetch(j) && Fetcher::write_manifest(j, why);
            if (!why.empty()) std::fprintf(stderr, "%s\n", why.c_str());
        } else if (std::find(order.begin(), order.end(), c) != order.end()) ok = upto(c);
        else if (c == "pretend" || c == "nofetch") {
            if (!exists(j.dir)) j.prepare_dirs();
            ok = j.phase(c);
        } else if (c == "package") {
            BinStore bins(ctx);
            ok = upto("install");
            if (ok) std::printf(">>> %s\n", bins.create(j).c_str());
        } else if (c == "merge" || c == "qmerge") {
            if (!ctx.root) fail("only root can install packages");
            if (c == "qmerge" && !exists(done("install"))) fail("there is no finished build to install");
            Merger m(ctx, inst);
            m.tell = [&](auto& cpv, auto& lines) { elog.add(cpv, lines); };
            ok = upto("install") && m.merge(j) && m.postinst_ok;
            if (ok && c == "merge" && !j.has("noclean")) j.clean();
        } else if (c == "unmerge") {
            Pkg* q = inst.find(p->cp, p->ver);
            if (!q) fail(p->cpv() + " is not installed");
            if (!ctx.root) fail("only root can remove packages");
            Merger m(ctx, inst);
            m.tell = [&](auto& cpv, auto& lines) { elog.add(cpv, lines); };
            ok = m.unmerge(*q);
        } else if (c == "config" || c == "info" || c == "prerm" || c == "postrm" || c == "preinst" || c == "postinst") {
            Pkg* q = inst.find(p->cp, p->ver);
            if (!q) fail(p->cpv() + " is not installed");
            Job k(ctx, *q, Job::InstalledPkg);
            k.prepare_dirs();
            if (exists(q->dir + "environment.bz2")) k.use_environment(q->dir + "environment.bz2");
            ok = k.phase(c);
            k.clean();
        } else fail("unknown command: " + c);
        if (!ok) return 1;
    }
    return 0;
}
} // namespace rp
