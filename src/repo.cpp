#include "repo.hpp"

#include "hash.hpp"
#include "sys.hpp"
#include "version.hpp"

#include <algorithm>
#include <mutex>
#include <sys/stat.h>
#include <thread>

namespace rp {
sv intern(sv s) {
    static StrSet pool;
    auto it = pool.find(s);
    if (it == pool.end()) it = pool.emplace(s).first;
    return *it;
}

const Dep& deps_of(Pkg& p, DepClass c) {
    if (!p.binary.empty() && p.packed[c]) return *p.packed[c];
    if (!(p.deps_ready & (1 << c))) {
        p.deps[c] = parse_dep(p.dep_text[c]);
        p.deps_ready |= 1 << c;
    }
    return p.deps[c];
}

static void set_slot(Pkg& p, sv v) {
    v = trim(v);
    size_t s = v.find('/');
    p.slot = v.substr(0, s);
    p.subslot = s == sv::npos ? p.slot : v.substr(s + 1);
}

StrMap<std::vector<Tree::Ref>>& Tree::category(sv cat) {
    if (auto it = cats_.find(cat); it != cats_.end()) return it->second;
    auto& m = cats_[std::string(cat)];
    for (size_t r = 0; r < cfg_.repos.size(); ++r) {
        auto& repo = cfg_.repos[r];
        if (repo.exheres) {
            auto in = recipes(int(r)).find(cat);
            if (in == recipes(int(r)).end()) continue;
            for (auto& [pn, dir] : in->second)
                for (auto& f : list_dir(dir)) {
                    auto o = exheres::origin(dir + "/" + f);
                    if (!o) continue;
                    std::string v = exheres::version(o->ver);
                    if (valid_version(v))
                        m[pn].push_back({v, cfg_.root + "/var/cache/edb/dep" + repo.sys_path + "/" + std::string(cat) + "/" + pn + "-" + v, int(r), dir + "/" + f});
                }
        } else if (repo.has_cache) {
            std::string dir = repo.path + "/metadata/md5-cache/" + std::string(cat);
            for (auto& f : list_dir(dir))
                if (auto pv = split_pf(f))
                    m[std::string(pv->first)].push_back({std::string(pv->second), dir + "/" + f, int(r)});
        } else {
            // No cache in the overlay: use what Portage generated for itself.
            std::string dir = repo.path + "/" + std::string(cat);
            for (auto& pn : list_dir(dir))
                for (auto& f : list_dir(dir + "/" + pn)) {
                    if (!f.ends_with(".ebuild")) continue;
                    sv pf = sv(f).substr(0, f.size() - 7);
                    auto pv = split_pf(pf);
                    if (!pv || pv->first != pn) continue;
                    m[pn].push_back({std::string(pv->second),
                                     cfg_.root + "/var/cache/edb/dep" + repo.sys_path + "/" + std::string(cat) + "/" +
                                         std::string(pf),
                                     int(r)});
                }
        }
    }
    return m;
}

// Where the packages of a repository of Exherbo's kind are, by the names they have here.
const StrMap<std::vector<std::pair<std::string, std::string>>>& Tree::recipes(int r) {
    if (auto it = recipes_.find(r); it != recipes_.end()) return it->second;
    auto& m = recipes_[r];
    std::string base = cfg_.repos[r].path + "/packages/";
    for (auto& cat : list_dir(base))
        for (auto& pn : list_dir(base + cat)) {
            if (pn == "exlibs" || !is_dir(base + cat + "/" + pn)) continue;
            std::string cp = cfg_.repos[r].target.name(cat + "/" + pn);
            size_t s = cp.find('/');
            m[cp.substr(0, s)].emplace_back(cp.substr(s + 1), base + cat + "/" + pn);
        }
    return m;
}

// Entries Portage made for itself carry the digests of the ebuild and of its eclasses.
bool cache_fresh(sv text, const std::string& ebuild, const std::string& root, const std::vector<std::string>& dirs) {
    static StrMap<std::string> sums; // eclasses come back again and again
    static std::mutex m;
    std::lock_guard guard(m);
    bool ok = false;
    each_line(text, [&](sv l) {
        if (l.starts_with("_md5_=")) ok = md5_file(ebuild) == l.substr(6);
    });
    each_line(text, [&](sv l) {
        if (!ok || !l.starts_with("_eclasses_=")) return;
        l.remove_prefix(11);
        std::vector<sv> f;
        while (!l.empty()) {
            size_t t = l.find('\t');
            f.push_back(l.substr(0, t));
            if (t == sv::npos) break;
            l.remove_prefix(t + 1);
        }
        auto sum = [&](const std::string& file) -> const std::string& {
            auto [it, fresh] = sums.try_emplace(file);
            if (fresh) it->second = md5_file(file);
            return it->second;
        };
        if (!dirs.empty()) {
            for (size_t i = 0; i + 1 < f.size(); i += 2) {
                std::string have;
                for (auto& d : dirs)
                    if (have.empty()) have = sum(d + "/" + std::string(f[i]) + ".eclass");
                ok = ok && have == f[i + 1];
            }
            return;
        }
        for (size_t i = 0; i + 2 < f.size(); i += 3) {
            std::string file = root + std::string(f[i + 1]) + "/" + std::string(f[i]) + (f[i].ends_with(".exlib") ? "" : ".eclass");
            ok = ok && sum(file) == f[i + 2];
        }
    });
    return ok;
}

static void parse_meta(Pkg& p) {
    p.eapi = "0";
    each_line(p.data, [&](sv l) {
        size_t e = l.find('=');
        if (e == sv::npos) return;
        sv k = l.substr(0, e), v = l.substr(e + 1);
        if (k == "DEPEND") p.dep_text[DEPEND] = v;
        else if (k == "BDEPEND") p.dep_text[BDEPEND] = v;
        else if (k == "RDEPEND") p.dep_text[RDEPEND] = v;
        else if (k == "IDEPEND") p.dep_text[IDEPEND] = v;
        else if (k == "PDEPEND") p.dep_text[PDEPEND] = v;
        else if (k == "SLOT") set_slot(p, v);
        else if (k == "EAPI") p.eapi = v;
        else if (k == "IUSE") p.iuse = v;
        else if (k == "USE") p.use = v;
        else if (k == "KEYWORDS") p.keywords = v;
        else if (k == "LICENSE") p.license = v;
        else if (k == "REQUIRED_USE") p.required_use = v;
    });
}
const std::vector<Pkg*>& Tree::versions(sv cp) {
    if (!binaries) return ebuilds(cp);
    if (auto it = bin_cp_.find(cp); it != bin_cp_.end()) return it->second;
    auto& out = bin_cp_[std::string(cp)];
    for (auto& b : binaries(cp)) {
        Pkg& p = pool_.emplace_back(std::move(b));
        p.cp = intern(cp);
        parse_meta(p);
        std::unordered_set<sv> on;
        each_word(p.use, [&](sv w) { on.insert(w); });
        StrSet seen;
        each_word(p.iuse, [&](sv w) {
            if (w[0] == '+' || w[0] == '-') w.remove_prefix(1);
            if (seen.emplace(w).second) p.flags.push_back({w, false, on.contains(w), true});
        });
        std::sort(p.flags.begin(), p.flags.end(), [](auto& a, auto& b) { return a.name < b.name; });
        p.flags_ready = p.binary_known = p.prebuilt = true;
        out.push_back(&p);
    }
    return out;
}
const std::vector<Pkg*>& Tree::ebuilds(sv cp) {
    if (auto it = by_cp_.find(cp); it != by_cp_.end()) return it->second;
    auto& out = by_cp_[std::string(cp)];
    size_t slash = cp.find('/');
    if (slash == sv::npos) return out;
    auto& cat = category(cp.substr(0, slash));
    auto refs = cat.find(cp.substr(slash + 1));
    if (refs == cat.end()) return out;
    sv name = intern(cp);
    for (auto& ref : refs->second) {
        auto text = read_file(ref.file);
        auto& repo = cfg_.repos[ref.repo];
        std::string ebuild = repo.path + "/" + std::string(cp) + "/" + std::string(cp.substr(slash + 1)) + "-" + ref.ver + ".ebuild";
        if (repo.exheres) {
            ebuild = ref.recipe;
            if (text && (text->find("\n_exheres_=" + repo.target.tag + "\n") == std::string::npos || !cache_fresh(*text, ebuild, cfg_.root))) text.reset();
        } else if (repo.has_cache) {
            // Overlays often forget to renew their cache. What Portage or this program made instead is the second choice.
            if (text && !cache_fresh(*text, ebuild, cfg_.root, cfg_.eclass_dirs(ref.repo))) {
                auto own = read_file(cfg_.root + "/var/cache/edb/dep" + repo.sys_path + "/" + std::string(cp.substr(0, slash)) + "/" +
                                     std::string(cp.substr(slash + 1)) + "-" + ref.ver);
                if (own && cache_fresh(*own, ebuild, cfg_.root)) text = std::move(own);
                else if (generate) text.reset();
            }
        } else if (text && !cache_fresh(*text, ebuild, cfg_.root)) text.reset();
        if (!text && generate) text = generate(ebuild, ref.repo);
        if (!text) {
            no_metadata.push_back(std::string(cp) + "-" + ref.ver + "::" + cfg_.repos[ref.repo].name);
            continue;
        }
        ++loaded;
        Pkg& p = pool_.emplace_back();
        p.cp = name;
        p.ver = ref.ver;
        p.repo = ref.repo;
        p.recipe = ref.recipe;
        p.data = std::move(*text);
        parse_meta(p);
        out.push_back(&p);
    }
    std::stable_sort(out.begin(), out.end(), [&](Pkg* a, Pkg* b) {
        if (int c = vercmp(a->ver, b->ver)) return c > 0;
        auto &x = cfg_.repos[a->repo], &y = cfg_.repos[b->repo];
        return x.priority != y.priority ? x.priority > y.priority : x.name > y.name;
    });
    return out;
}

std::vector<std::string> Tree::categories() const {
    StrSet c;
    for (auto& r : cfg_.repos) {
        if (r.exheres) {
            for (auto& [cat, in] : const_cast<Tree*>(this)->recipes(int(&r - cfg_.repos.data()))) c.insert(cat);
            continue;
        }
        std::vector<std::string> known;
        if (auto t = read_file(r.path + "/profiles/categories")) each_word(*t, [&](sv w) { known.emplace_back(w); });
        for (auto& k : known)
            if (is_dir(r.path + "/" + k)) c.insert(k);
        for (auto& n : list_dir(r.path))
            if ((n.find('-') != std::string::npos || n == "virtual") && is_dir(r.path + "/" + n)) c.insert(n);
    }
    std::vector<std::string> v(c.begin(), c.end());
    std::sort(v.begin(), v.end());
    return v;
}
std::vector<std::string> Tree::names(sv cat) {
    std::vector<std::string> v;
    for (auto& [n, refs] : category(cat)) v.push_back(n);
    std::sort(v.begin(), v.end());
    return v;
}

std::vector<std::string> Tree::find_name(sv pn) {
    StrSet cats;
    for (auto& r : cfg_.repos)
        if (r.exheres)
            for (auto& [cat, in] : recipes(int(&r - cfg_.repos.data()))) cats.insert(cat);
        else for (auto& c : list_dir(r.has_cache ? r.path + "/metadata/md5-cache" : r.path)) cats.insert(c);
    std::vector<std::string> r;
    for (auto& c : cats)
        if (auto& m = category(c); m.contains(pn)) r.push_back(c + "/" + std::string(pn));
    std::sort(r.begin(), r.end());
    return r;
}

Installed::Installed(const Config& c) {
    std::string base = c.root + "/var/db/pkg/";
    std::vector<std::string> dirs;
    for (auto& cat : list_dir(base))
        for (auto& pf : list_dir(base + cat))
            if (auto pv = split_pf(pf)) {
                Pkg& p = pool_.emplace_back();
                p.cp = intern(cat + "/" + std::string(pv->first));
                p.ver = pv->second;
                p.installed = true;
                p.dir = base + cat + "/" + pf + "/";
                dirs.push_back(p.dir);
            }
    // One small file per field and package: worth reading on several threads.
    std::vector<std::jthread> pool;
    size_t t = std::clamp<size_t>(std::thread::hardware_concurrency(), 1, 16);
    for (size_t k = 0; k < t; ++k)
        pool.emplace_back([&, k] {
            for (size_t i = k; i < dirs.size(); i += t) read_installed(pool_[i], c);
        });
    pool.clear();
    for (auto& s : c.provided)
        if (size_t sl = s.find('/'); sl != std::string::npos)
            if (auto pv = split_pf(sv(s).substr(sl + 1))) {
                Pkg& p = pool_.emplace_back();
                p.cp = intern(s.substr(0, sl + 1) + std::string(pv->first));
                p.ver = pv->second;
                p.installed = p.flags_ready = true;
                p.slot = p.subslot = "0";
            }
    for (auto& p : pool_) {
        all.push_back(&p);
        by_cp_[std::string(p.cp)].push_back(&p);
    }
    for (auto& [k, v] : by_cp_)
        std::sort(v.begin(), v.end(), [](Pkg* a, Pkg* b) { return vercmp(a->ver, b->ver) > 0; });
}

Pkg* Installed::add(const Config& c, const std::string& cat, const std::string& pf) {
    std::unique_lock g(lock);
    auto pv = split_pf(pf);
    if (!pv) return nullptr;
    Pkg& p = pool_.emplace_back();
    p.cp = intern(cat + "/" + std::string(pv->first));
    p.ver = pv->second;
    p.installed = true;
    p.dir = c.root + "/var/db/pkg/" + cat + "/" + pf + "/";
    read_installed(p, c);
    all.push_back(&p);
    auto& v = by_cp_[std::string(p.cp)];
    v.push_back(&p);
    std::sort(v.begin(), v.end(), [](Pkg* a, Pkg* b) { return vercmp(a->ver, b->ver) > 0; });
    return &p;
}
void Installed::remove(Pkg* p) {
    std::unique_lock g(lock);
    std::erase(all, p);
    if (auto it = by_cp_.find(p->cp); it != by_cp_.end()) std::erase(it->second, p);
}

void Installed::refresh(const Config& c) {
    std::string base = c.root + "/var/db/pkg/";
    std::unordered_set<std::string> known;
    std::vector<Pkg*> gone;
    std::vector<std::pair<std::string, std::string>> fresh;
    {
        std::shared_lock g(lock);
        for (Pkg* p : all) known.insert(p->dir);
    }
    for (auto& cat : list_dir(base))
        for (auto& pf : list_dir(base + cat))
            if (!known.erase(base + cat + "/" + pf + "/") && split_pf(pf)) fresh.emplace_back(cat, pf);
    for (Pkg* p : std::vector(all))
        if (known.contains(p->dir)) remove(p);
    for (auto& [cat, pf] : fresh) add(c, cat, pf);
}

// One small file per field.
void read_installed(Pkg& p, const Config& c) {
    static constexpr const char* names[] = {"SLOT",    "EAPI",    "KEYWORDS", "IUSE",    "USE",       "repository",
                                            "DEPEND",  "BDEPEND", "RDEPEND",  "IDEPEND", "PDEPEND"};
    constexpr size_t n = std::size(names);
    size_t at[n + 1] = {};
    for (size_t k = 0; k < n; ++k) {
        if (auto t = read_file(p.dir + names[k])) p.data += *t;
        at[k + 1] = p.data.size();
    }
    auto f = [&](size_t k) { return trim(sv(p.data).substr(at[k], at[k + 1] - at[k])); };
    set_slot(p, f(0));
    p.eapi = f(1);
    p.keywords = f(2);
    p.iuse = f(3);
    p.use = f(4);
    p.repo = c.repo_index(f(5));
    for (size_t d = 0; d < DEP_CLASSES; ++d) p.dep_text[d] = p.recorded[d] = f(6 + d);
    StrSet on;
    each_word(p.use, [&](sv w) { on.emplace(w); });
    each_word(p.iuse, [&](sv w) {
        bool dflt = w[0] == '+';
        if (dflt || w[0] == '-') w.remove_prefix(1);
        p.flags.push_back({w, dflt, on.contains(w), false});
    });
    std::sort(p.flags.begin(), p.flags.end(), [](auto& a, auto& b) { return a.name < b.name; });
    p.flags_ready = true;
}

const std::vector<Pkg*>& Installed::versions(sv cp) const {
    static const std::vector<Pkg*> none;
    auto it = by_cp_.find(cp);
    return it == by_cp_.end() ? none : it->second;
}
Pkg* Installed::find(sv cp, sv ver) const {
    for (Pkg* p : versions(cp))
        if (p->ver == ver) return p;
    return nullptr;
}
Pkg* Installed::in_slot(sv cp, sv slot) const {
    for (Pkg* p : versions(cp))
        if (p->slot == slot) return p;
    return nullptr;
}
} // namespace rp
