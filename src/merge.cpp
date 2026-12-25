#include "merge.hpp"

#include "hash.hpp"
#include "json.hpp"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fnmatch.h>
#include <set>
#include <sys/xattr.h>
#include <unistd.h>

namespace rp {
// The same name every time: what a killed program left is used up by the next try.
static std::string temp_name(const std::string& base) {
    if (base.size() < 240) return "._rp_" + base;
    return "._rp_" + std::to_string(std::hash<std::string>{}(base)) + "_" + base.substr(0, 200);
}
// ---- CONTENTS ----------------------------------------------------------------
Contents read_contents(const std::string& file) {
    Contents c;
    auto t = read_file(file);
    if (t) each_line(*t, [&](sv l) {
        if (l.size() < 5) return;
        sv kind = l.substr(0, 3), rest = l.substr(4);
        Entry e;
        if (kind == "dir") e.type = Entry::Dir;
        else if (kind == "fif") e.type = Entry::Fif;
        else if (kind == "dev") e.type = Entry::Dev;
        else {
            size_t s = rest.rfind(' ');
            if (s == sv::npos) return;
            e.mtime = std::strtoll(std::string(rest.substr(s + 1)).c_str(), nullptr, 10);
            rest = rest.substr(0, s);
            if (kind == "obj") {
                e.type = Entry::Obj;
                s = rest.rfind(' ');
                if (s == sv::npos) return;
                e.md5 = rest.substr(s + 1);
                rest = rest.substr(0, s);
            } else if (kind == "sym") {
                e.type = Entry::Sym;
                s = rest.find(" -> ");
                if (s == sv::npos) return;
                e.target = rest.substr(s + 4);
                rest = rest.substr(0, s);
            } else return;
        }
        c.emplace(rest, std::move(e));
    });
    return c;
}
std::string format_contents(const Contents& c) {
    std::string r;
    for (auto& [p, e] : c) switch (e.type) {
        case Entry::Dir: r += "dir " + p + "\n"; break;
        case Entry::Fif: r += "fif " + p + "\n"; break;
        case Entry::Dev: r += "dev " + p + "\n"; break;
        case Entry::Obj: r += "obj " + p + " " + e.md5 + " " + std::to_string(e.mtime) + "\n"; break;
        case Entry::Sym: r += "sym " + p + " -> " + e.target + " " + std::to_string(e.mtime) + "\n"; break;
        }
    return r;
}

const std::pair<const std::string, Entry>* Owner::find(const std::string& path) const {
    if (auto it = c_->find(path); it != c_->end()) return &*it;
    if (!ready_) {
        for (auto& [p, e] : *c_) names_[base_name(p)].push_back(&p);
        ready_ = true;
    }
    auto it = names_.find(base_name(path));
    if (it == names_.end()) return nullptr;
    struct stat a, b;
    if (stat(dir_name(root_ + path).c_str(), &a)) return nullptr;
    for (auto* p : it->second)
        if (!stat(dir_name(root_ + *p).c_str(), &b) && a.st_dev == b.st_dev && a.st_ino == b.st_ino) return &*c_->find(*p);
    return nullptr;
}

// ---- configuration files -----------------------------------------------------
Protect::Protect(const std::string& root, sv dirs, sv masked) {
    auto fill = [&](sv list, std::vector<Dir>& out) {
        each_word(list, [&](sv w) {
            std::string p = std::string(w);
            while (p.size() > 1 && p.ends_with("/")) p.pop_back();
            out.push_back({root + p, is_dir(root + p)});
        });
    };
    fill(dirs, on_), fill(masked, off_);
}
bool Protect::covers(const std::string& f) const {
    size_t yes = 0, no = 0;
    auto hit = [&](const Dir& d) { return f == d.path || (d.is_dir && f.starts_with(d.path + "/")); };
    for (auto& d : on_)
        if (hit(d)) yes = std::max(yes, d.path.size());
    for (auto& d : off_)
        if (hit(d)) no = std::max(no, d.path.size());
    return yes && yes > no;
}
std::string proposal_name(const std::string& dest, const std::string& md5, const std::string& link, bool force) {
    if (!force && !exists(dest)) return dest;
    std::string dir = dir_name(dest), name = base_name(dest), last;
    int top = -1;
    for (auto& f : list_all(dir))
        if (f.size() == name.size() + 10 && f.starts_with("._cfg") && f[9] == '_' && f.ends_with(name) &&
            f.find_first_not_of("0123456789", 5) == 9 && std::atoi(f.c_str() + 5) > top)
            top = std::atoi(f.c_str() + 5), last = dir + "/" + f;
    if (!last.empty()) {
        std::string t = link_target(last);
        if (link.empty() ? t.empty() && md5_file(last) == md5 : t == link) return last;
    }
    char n[32];
    std::snprintf(n, sizeof n, "._cfg%04d_", top + 1);
    return dir + "/" + n + name;
}

// ---- env-update --------------------------------------------------------------
static std::vector<std::string> split_on(const std::string& s, char c) {
    std::vector<std::string> v;
    size_t i = 0;
    while (i <= s.size()) {
        size_t e = std::min(s.find(c, i), s.size());
        if (e > i) v.push_back(s.substr(i, e - i));
        i = e + 1;
    }
    return v;
}
std::map<std::string, std::string> read_env_d(const Config& cfg) {
    std::vector<Vars> files;
    for (auto& f : list_all(cfg.host("/etc/env.d"))) {
        if (f.size() < 3 || !std::isdigit(static_cast<unsigned char>(f[0])) || !std::isdigit(static_cast<unsigned char>(f[1])) ||
            f.ends_with("~") || f.ends_with(".bak"))
            continue;
        std::string p = cfg.host("/etc/env.d/") + f;
        if (is_dir(p)) continue;
        auto t = read_file(p);
        if (!t) continue;
        Vars none, out;
        parse_shell_vars(*t, none, out, {}, false);
        files.push_back(std::move(out));
    }
    std::set<std::string> space{"CONFIG_PROTECT", "CONFIG_PROTECT_MASK"};
    std::set<std::string> colon{"ADA_INCLUDE_PATH", "ADA_OBJECTS_PATH", "CLASSPATH", "INFODIR", "INFOPATH", "KDEDIRS", "LDPATH", "MANPATH", "PATH",
                                "PKG_CONFIG_PATH", "PYTHONPATH", "ROOTPATH"};
    for (auto& f : files) {
        if (f.contains("SPACE_SEPARATED")) each_word(f["SPACE_SEPARATED"], [&](sv w) { space.emplace(w); });
        if (f.contains("COLON_SEPARATED")) each_word(f["COLON_SEPARATED"], [&](sv w) { colon.emplace(w); });
    }
    std::map<std::string, std::string> env;
    std::map<std::string, std::vector<std::string>> lists;
    for (auto& f : files)
        for (auto& [k, v] : f) {
            if (k == "SPACE_SEPARATED" || k == "COLON_SEPARATED") continue;
            bool s = space.contains(k);
            if (!s && !colon.contains(k)) {
                env[k] = v;
                continue;
            }
            auto& l = lists[k];
            std::vector<std::string> items;
            if (s) each_word(v, [&](sv w) { items.emplace_back(w); });
            else items = split_on(v, ':');
            for (auto& i : items)
                if (std::find(l.begin(), l.end(), i) == l.end()) l.push_back(i);
        }
    for (auto& [k, l] : lists)
        if (!l.empty()) env[k] = join(l, space.contains(k) ? " " : ":");
    return env;
}
void Merger::env_update(bool libraries) {
    auto env = read_env_d(cfg_);
    std::string conf = "# ld.so.conf autogenerated by env-update; make all changes to\n# contents of /etc/env.d directory.\n";
    for (auto& d : split_on(env["LDPATH"], ':')) conf += d + "\n";
    env.erase("LDPATH");
    auto put = [&](const std::string& f, const std::string& text) {
        if (read_file(cfg_.host(f)).value_or("") == text) return false;
        make_dirs(dir_name(cfg_.host(f)));
        write_file(cfg_.host(f), text, 0644);
        return true;
    };
    if (put("/etc/ld.so.conf", conf)) libraries = true;
    if (libraries && !access(cfg_.host("/sbin/ldconfig").c_str(), X_OK)) {
        say(">>> Regenerating " + cfg_.root + "/etc/ld.so.cache...");
        if (int r = run({cfg_.host("/sbin/ldconfig"), "-X", "-r", cfg_.root.empty() ? "/" : cfg_.root})) say("!!! ldconfig failed with exit status " + std::to_string(r));
    }
    std::string note = "# THIS FILE IS AUTOMATICALLY GENERATED BY env-update.\n# DO NOT EDIT THIS FILE.";
    std::string sh = note + " CHANGES TO STARTUP PROFILES\n# GO INTO /etc/profile NOT /etc/profile.env\n\n";
    std::string csh = note + " CHANGES TO STARTUP PROFILES\n# GO INTO /etc/csh.cshrc NOT /etc/csh.env\n\n";
    std::string systemd = note + "\n\n";
    for (auto& [k, v] : env) {
        bool dollar = v.starts_with("$") && !v.starts_with("${");
        sh += "export " + k + (dollar ? "=$'" + v.substr(1) : "='" + v) + "'\n";
        csh += "setenv " + k + " '" + v + "'\n";
        if (!v.empty()) systemd += k + "=" + v + "\n";
    }
    put("/etc/profile.env", sh);
    put("/etc/csh.env", csh);
    put("/etc/environment.d/10-gentoo-env.conf", systemd);
}

// ---- who needs which library -------------------------------------------------
std::pair<dev_t, ino_t> LinkMap::key(const std::string& path) const {
    struct stat st;
    if (stat((root_ + path).c_str(), &st)) return {0, 0};
    return {st.st_dev, st.st_ino};
}
LinkMap::LinkMap(const Config& c, const Installed& inst, const std::string& first, const std::vector<std::string>& extra) : root_(c.root) {
    std::vector<std::string> dirs{"/lib", "/usr/lib", "/lib64", "/usr/lib64"};
    std::set<std::string> seen;
    std::function<void(const std::string&)> conf = [&](const std::string& f) {
        if (!seen.insert(f).second) return;
        if (auto t = read_file(root_ + f)) each_line(*t, [&](sv l) {
            l = trim(l.substr(0, l.find('#')));
            if (l.starts_with("include")) {
                std::string g(trim(l.substr(7)));
                if (!g.starts_with("/")) g = "/etc/" + g;
                for (auto& n : list_dir(root_ + dir_name(g)))
                    if (!fnmatch(base_name(g).c_str(), n.c_str(), 0)) conf(dir_name(g) + "/" + n);
            } else if (l.starts_with("/")) dirs.emplace_back(l);
        });
    };
    conf("/etc/ld.so.conf");
    for (auto& d : dirs)
        if (auto k = key(d); k.second) default_dirs_.push_back(k);
    auto lines = [&](const std::string& text) {
        each_line(text, [&](sv l) {
            auto f = std::vector<std::string>();
            size_t i = 0;
            while (i <= l.size()) {
                size_t e = std::min(l.find(';', i), l.size());
                f.emplace_back(l.substr(i, e - i));
                i = e + 1;
            }
            if (f.size() < 5) return;
            std::string cat = f.size() > 5 ? f[5] : "";
            if (cat.empty()) cat = f[0] == "X86_64" ? "x86_64" : f[0] == "386" ? "x86_32" : f[0];
            add(f[1], cat, f[2], f[3], f[4]);
        });
    };
    lines(first); // the newest knowledge about a file comes first and stays
    for (auto& p : extra)
        if (auto e = read_elf(root_ + p); e && e->dynamic) add(p, e->category(), e->soname, e->rpath, join(e->needed, ","));
    for (Pkg* p : inst.all)
        if (auto t = read_file(p->dir + "NEEDED.ELF.2")) lines(*t);
    for (auto& [k, o] : objs_) {
        if (!o.soname.empty()) by_soname_[{o.category, o.soname}].first.push_back(&o);
        for (auto& n : o.needed) by_soname_[{o.category, n}].second.push_back(&o);
    }
}
void LinkMap::add(const std::string& path, const std::string& cat, const std::string& soname, const std::string& rpath, const std::string& needed) {
    auto k = key(path);
    if (!k.second) return;
    auto [it, fresh] = objs_.try_emplace(k);
    Obj& o = it->second;
    if (std::find(o.paths.begin(), o.paths.end(), path) == o.paths.end()) o.paths.push_back(path);
    if (!fresh) return;
    o.category = cat, o.soname = soname;
    o.needed = split_on(needed, ',');
    for (auto r : split_on(rpath, ':')) {
        for (sv origin : {"${ORIGIN}", "$ORIGIN"})
            for (size_t i; (i = r.find(origin)) != std::string::npos;) r.replace(i, origin.size(), dir_name(path));
        if (auto d = key(r); d.second) o.dirs.push_back(d);
    }
    o.dirs.insert(o.dirs.end(), default_dirs_.begin(), default_dirs_.end());
}
const LinkMap::Obj* LinkMap::object(const std::string& path) const {
    auto it = objs_.find(key(path));
    return it == objs_.end() ? nullptr : &it->second;
}
std::vector<const LinkMap::Obj*> LinkMap::consumers(const std::string& path, const Not& ignore) const {
    std::vector<const Obj*> out;
    const Obj* lib = object(path);
    if (!lib || lib->soname.empty()) return out;
    // Another file behind the name programs ask for means this one is not used at all.
    std::string link = dir_name(path) + "/" + lib->soname;
    if (exists(root_ + link) && key(link) != key(path)) return out;
    auto it = by_soname_.find({lib->category, lib->soname});
    if (it == by_soname_.end()) return out;
    std::vector<std::pair<dev_t, ino_t>> here, elsewhere;
    for (auto& p : lib->paths) here.push_back(key(dir_name(p)));
    for (auto* o : it->second.first)
        for (auto& p : o->paths)
            if (o != lib && !ignore(p)) elsewhere.push_back(key(dir_name(p)));
    auto meets = [](auto& a, auto& b) { return std::any_of(a.begin(), a.end(), [&](auto& x) { return std::find(b.begin(), b.end(), x) != b.end(); }); };
    for (auto* c : it->second.second)
        if (!meets(elsewhere, c->dirs) && meets(here, c->dirs)) out.push_back(c);
    return out;
}
std::vector<const LinkMap::Obj*> LinkMap::providers(const Obj& c, const std::string& soname) const {
    std::vector<const Obj*> out;
    auto it = by_soname_.find({c.category, soname});
    if (it != by_soname_.end())
        for (auto* o : it->second.first)
            for (auto& p : o->paths)
                if (std::find(c.dirs.begin(), c.dirs.end(), key(dir_name(p))) != c.dirs.end()) {
                    out.push_back(o);
                    break;
                }
    return out;
}

PreservedLibs::PreservedLibs(const Config& c) : file(c.host("/var/lib/portage/preserved_libs_registry")) {
    auto t = read_file(file);
    auto j = t ? Json::parse(*t) : std::nullopt;
    if (!j) return;
    for (auto& [k, v] : j->members) {
        if (v.items.size() != 3) continue;
        Rec r{v.items[0].text, v.items[1].text, {}};
        for (auto& p : v.items[2].items) r.paths.push_back(p.text);
        recs[k] = std::move(r);
    }
}
void PreservedLibs::save() const {
    Json j;
    j.kind = Json::Object;
    for (auto& [k, r] : recs) {
        if (r.paths.empty()) continue;
        std::vector<Json> p;
        for (auto& x : r.paths) p.push_back(Json::str(x));
        j.members[k] = Json::array({Json::str(r.cpv), Json::str(r.counter), Json::array(std::move(p))});
    }
    std::string text = j.dump();
    if (read_file(file).value_or("{}") == text) return;
    make_dirs(dir_name(file));
    write_file(file, text, 0644);
}

// ---- helpers of the merger ---------------------------------------------------
std::string Merger::next_counter() {
    std::string f = cfg_.host("/var/cache/edb/counter");
    long n = -1;
    if (auto t = read_file(f)) n = std::atol(t->c_str());
    if (n < 0)
        for (Pkg* p : inst_.all)
            if (auto t = read_file(p->dir + "COUNTER")) n = std::max(n, std::atol(t->c_str()));
    make_dirs(dir_name(f));
    write_file(f, std::to_string(++n), 0644);
    return std::to_string(n);
}
void Merger::drop_from_contents(Pkg& p, const std::set<std::string>& paths) {
    auto c = read_contents(p.dir + "CONTENTS");
    size_t n = c.size();
    std::set<std::string> names; // it may have recorded them through another directory: /usr/sbin/x, where sbin is a link to bin
    {
        Owner o(c, cfg_.root);
        for (auto& f : paths)
            if (auto* e = o.find(f); e && e->second.type != Entry::Dir) names.insert(e->first);
    }
    for (auto& f : names) c.erase(f);
    if (c.size() != n) write_file(p.dir + "CONTENTS", format_contents(c), 0644);
}
std::vector<std::pair<Pkg*, std::string>> Merger::owners(const std::vector<std::string>& paths) const {
    std::vector<std::pair<Pkg*, std::string>> r;
    for (Pkg* p : inst_.all) {
        auto c = read_contents(p->dir + "CONTENTS");
        Owner o(c, cfg_.root);
        for (auto& f : paths)
            if (o.find(f)) r.emplace_back(p, f);
    }
    return r;
}

// INSTALL_MASK: patterns with a slash in front are paths, others are names; "-" brings something back.
void Merger::mask_image(Job& j) {
    std::vector<std::string> pat;
    each_word(j.vars["INSTALL_MASK"], [&](sv w) { pat.emplace_back(w); });
    if (j.has("nodoc")) pat.push_back("/usr/share/doc"), pat.push_back("/usr/share/gtk-doc");
    if (j.has("noinfo")) pat.push_back("/usr/share/info");
    if (j.has("noman")) pat.push_back("/usr/share/man");
    if (pat.empty()) return;
    auto masked = [&](const std::string& path) {
        bool r = false;
        for (auto p : pat) {
            bool on = !p.starts_with("-");
            if (!on) p.erase(0, 1);
            bool hit;
            if (p.starts_with("/")) {
                while (p.size() > 1 && p.ends_with("/")) p.pop_back();
                hit = !fnmatch(p.c_str(), path.c_str(), 0) || !fnmatch((p + "/*").c_str(), path.c_str(), 0);
            } else hit = !fnmatch(p.c_str(), base_name(path).c_str(), 0);
            if (hit) r = on;
        }
        return r;
    };
    std::vector<std::string> dirs;
    walk_tree(j.image, [&](const std::string& p, const struct stat& st) {
        if (S_ISDIR(st.st_mode)) {
            if (masked(p)) dirs.push_back(p);
        } else if (masked(p)) unlink((j.image + p).c_str());
    });
    for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) rmdir((j.image + *it).c_str());
}

// Files that exist and belong to something else.
bool Merger::collisions(Job& j, const std::vector<Pkg*>& mine) {
    std::vector<Contents> had;
    had.reserve(mine.size());
    std::vector<Owner> own;
    for (Pkg* p : mine) had.push_back(read_contents(p->dir + "CONTENTS"));
    for (auto& c : had) own.emplace_back(c, cfg_.root);
    Protect protect(cfg_.root, cfg_.get("CONFIG_PROTECT"), cfg_.get("CONFIG_PROTECT_MASK"));
    std::set<std::pair<dev_t, ino_t>> preserved;
    PreservedLibs libs(cfg_);
    for (auto& [k, r] : libs.recs)
        for (auto& p : r.paths)
            if (struct stat st; !lstat((cfg_.root + p).c_str(), &st)) preserved.insert({st.st_dev, st.st_ino});
    std::vector<std::string> ignore;
    each_word(j.vars["COLLISION_IGNORE"], [&](sv w) {
        std::string s(w);
        while (s.size() > 1 && s.ends_with("/")) s.pop_back();
        if (is_dir(cfg_.root + s)) s += "/*";
        ignore.push_back(s);
    });
    std::vector<std::string> hits, blocked, lines;
    walk_tree(j.image, [&](const std::string& p, const struct stat& st) {
        // The list of files has one line for each.
        if (p.find_first_of("\n\r") != std::string::npos || (S_ISLNK(st.st_mode) && link_target(j.image + p).find_first_of("\n\r") != std::string::npos)) lines.push_back(p);
        if (S_ISDIR(st.st_mode)) return;
        std::string dest = cfg_.root + p, name = p;
        struct stat d;
        if (lstat(dest.c_str(), &d)) {
            if (errno != ENOTDIR) return;
            do name = dir_name(name); // a file stands where a directory is needed
            while (name != "/" && lstat((cfg_.root + name).c_str(), &d));
            if (S_ISDIR(d.st_mode)) return;
        }
        if (S_ISDIR(d.st_mode)) {
            // A link to a directory gets another name later on; anything else must not take its place.
            if (S_ISLNK(st.st_mode) && !is_dir(j.image + p)) blocked.push_back(p);
            return;
        }
        if (preserved.contains({d.st_dev, d.st_ino})) return;
        for (auto& o : own)
            if (o.find(name)) return;
        if (protect.covers(cfg_.root + name)) return;
        for (auto& g : ignore)
            if (!fnmatch(g.c_str(), name.c_str(), 0)) return;
        hits.push_back(name);
    });
    if (hits.empty() && blocked.empty() && lines.empty()) return false;
    auto err = [&](const std::string& m) {
        say(" * " + m);
        append_file(j.temp + "/logging/preinst", "ERROR " + m + "\n");
    };
    if (!lines.empty()) err("File names with line breaks cannot be installed: " + std::to_string(lines.size()));
    if (!blocked.empty()) {
        err("A symlink cannot replace a directory; these are directories now:");
        for (auto& p : blocked) err("  " + p);
    }
    auto who = owners(hits);
    if (!hits.empty()) {
        err("This package wants to overwrite files that do not belong to it:");
        for (auto& p : hits) {
            std::string s;
            for (auto& [o, f] : who)
                if (f == p) s += " " + o->cpv();
            err("  " + p + (s.empty() ? "" : "  (" + s.substr(1) + ")"));
        }
    }
    bool stop = !blocked.empty() || (!hits.empty() && j.has("collision-protect")) || (!who.empty() && j.has("protect-owned"));
    if (stop) err("Package " + j.pkg.cpv() + " NOT merged because of these files.");
    return stop;
}

static bool same_attributes(const std::string& a, const std::string& b) {
    return llistxattr(a.c_str(), nullptr, 0) <= 0 && llistxattr(b.c_str(), nullptr, 0) <= 0;
}

Contents Merger::copy(Job& j, Pkg* old) {
    Contents out, before;
    if (old) before = read_contents(old->dir + "CONTENTS");
    Owner had(before, cfg_.root);
    Protect protect(cfg_.root, cfg_.get("CONFIG_PROTECT"), cfg_.get("CONFIG_PROTECT_MASK"));
    bool if_modified = j.has("config-protect-if-modified") && old;
    // What was offered before and turned down is not offered again.
    std::string memory_file = cfg_.host("/var/lib/portage/config");
    std::map<std::string, std::string> memory;
    if (auto t = read_file(memory_file)) each_line(*t, [&](sv l) {
        size_t s = l.rfind(' ');
        if (s != sv::npos && l[0] == '/') memory[std::string(l.substr(0, s))] = l.substr(s + 1);
    });
    auto memory_before = memory;
    bool confmem = !j.has("noconfmem");

    auto backup = [&](const std::string& p) {
        for (int i = 0;; ++i) {
            char n[32];
            std::snprintf(n, sizeof n, ".backup.%04d", i);
            if (!exists(p + n)) return p + n;
        }
    };
    std::map<std::pair<dev_t, ino_t>, std::vector<std::string>> hard;
    std::vector<std::pair<std::string, struct stat>> links;
    // Where a file goes: its own place, a ._cfg name, or nowhere.
    auto place = [&](const std::string& p, const std::string& md5, const std::string& link, const struct stat& st) -> std::string {
        std::string dest = cfg_.root + p;
        if (!protect.covers(dest) || (S_ISREG(st.st_mode) && !st.st_size && base_name(p).starts_with(".keep"))) return dest;
        struct stat d;
        bool there = !lstat(dest.c_str(), &d);
        std::string now_link = there && S_ISLNK(d.st_mode) ? link_target(dest) : "";
        std::string now = !there ? "" : S_ISREG(d.st_mode) ? md5_file(dest) : digest(now_link, MD5).md5;
        bool guarded = true, move = true, force = false;
        if (auto* k = old ? had.find(p) : nullptr) {
            if (!there) force = true; // it was removed on purpose
            else if (if_modified && (k->second.type == Entry::Obj ? k->second.md5 == now : k->second.type == Entry::Sym && k->second.target == now_link))
                guarded = false;
        }
        if (guarded && there) {
            auto m = memory.find(p);
            if (md5 == now) guarded = false;
            else if (m != memory.end() && m->second == md5) move = guarded = !confmem;
            if (guarded && now_link != link) force = true;
            if (move) memory[p] = md5;
            else if (m != memory.end() && m->second == now) memory.erase(m);
        }
        if (!move) return {};
        if (!guarded || (!there && !force)) return dest;
        ++proposals;
        return proposal_name(dest, md5, link, force);
    };
    walk_tree(j.image, [&](const std::string& p, const struct stat& st) {
        if (interrupted()) fail("interrupted");
        std::string src = j.image + p, dest = cfg_.root + p;
        struct stat d;
        bool there = !lstat(dest.c_str(), &d);
        if (S_ISDIR(st.st_mode)) {
            out[p].type = Entry::Dir;
            if (is_dir(dest)) return; // also through a symlink
            if (there) {
                std::string b = backup(dest);
                say("!!! a directory is needed where a file is; moved it to " + b);
                if (rename(dest.c_str(), b.c_str())) fail_errno("cannot move " + dest);
            }
            if (mkdir(dest.c_str(), 0700)) fail_errno("cannot create " + dest);
            if (lchown(dest.c_str(), st.st_uid, st.st_gid)) fail_errno("chown " + dest);
            chmod(dest.c_str(), st.st_mode & 07777);
            copy_xattrs(src, dest);
            return;
        }
        if (S_ISLNK(st.st_mode)) {
            links.emplace_back(p, st); // after everything they may point to
            return;
        }
        Entry e;
        if (!S_ISREG(st.st_mode)) {
            e.type = S_ISFIFO(st.st_mode) ? Entry::Fif : Entry::Dev;
            if (!there) {
                if (mknod(dest.c_str(), st.st_mode, st.st_rdev)) fail_errno("cannot create " + dest);
                if (lchown(dest.c_str(), st.st_uid, st.st_gid)) fail_errno("chown " + dest);
                chmod(dest.c_str(), st.st_mode & 07777);
            }
            out[p] = e;
            return;
        }
        e.type = Entry::Obj, e.md5 = md5_file(src), e.mtime = st.st_mtime;
        if (e.md5.empty()) fail("cannot read " + src);
        out[p] = e;
        std::string to = place(p, e.md5, "", st);
        if (to.empty()) return;
        if (there && S_ISDIR(d.st_mode)) {
            to = backup(dest);
            say("!!! a directory stands where a file belongs; the file is now " + to);
        }
        there = !lstat(to.c_str(), &d);
        auto& twins = hard[{st.st_dev, st.st_ino}];
        if (there && S_ISREG(d.st_mode) && twins.empty() && st.st_nlink == 1 && d.st_nlink == 1 && d.st_size == st.st_size && d.st_mode == st.st_mode &&
            d.st_uid == st.st_uid && d.st_gid == st.st_gid && same_attributes(src, to) && md5_file(to) == e.md5) {
            struct timespec t[2] = {st.st_atim, st.st_mtim};
            utimensat(AT_FDCWD, to.c_str(), t, 0);
            return;
        }
        std::string tmp = dir_name(to) + "/" + temp_name(base_name(to));
        unlink(tmp.c_str());
        bool linked = false;
        for (auto& t : twins)
            if (!link(t.c_str(), tmp.c_str())) {
                linked = true;
                break;
            }
        if (!linked) clone_file(src, tmp, st);
        if (rename(tmp.c_str(), to.c_str())) {
            int k = errno;
            unlink(tmp.c_str());
            errno = k;
            fail_errno("cannot install " + to);
        }
        unlink(tmp.c_str()); // rename() does nothing when both are the same file already
        twins.push_back(to);
    });
    for (auto& [p, st] : links) {
        std::string src = j.image + p, t = link_target(src);
        if (t.starts_with(j.image + "/")) t = t.substr(j.image.size());
        Entry e;
        e.type = Entry::Sym, e.target = t, e.mtime = st.st_mtime;
        out[p] = e;
        std::string to = place(p, digest(t, MD5).md5, t, st);
        if (to.empty()) continue;
        struct stat d;
        if (!lstat(to.c_str(), &d) && S_ISDIR(d.st_mode)) to = backup(to);
        std::string tmp = dir_name(to) + "/" + temp_name(base_name(to));
        unlink(tmp.c_str());
        if (symlink(t.c_str(), tmp.c_str())) fail_errno("cannot create " + to);
        if (lchown(tmp.c_str(), st.st_uid, st.st_gid)) fail_errno("chown " + to);
        struct timespec ts[2] = {st.st_atim, st.st_mtim};
        utimensat(AT_FDCWD, tmp.c_str(), ts, AT_SYMLINK_NOFOLLOW);
        if (rename(tmp.c_str(), to.c_str())) fail_errno("cannot install " + to);
    }
    if (memory != memory_before) {
        std::string s;
        for (auto& [k, v] : memory) s += k + " " + v + "\n";
        make_dirs(dir_name(memory_file));
        write_file(memory_file, s, 0644);
    }
    return out;
}

// Libraries of the old version that something still uses and nothing replaces.
std::set<std::string> Merger::to_preserve(const Contents& old, const Contents* now, const std::string& needed) {
    std::set<std::string> keep;
    Owner was(old, cfg_.root);
    std::optional<Owner> is;
    if (now) is.emplace(*now, cfg_.root);
    std::vector<std::string> libs;
    for (auto& [p, e] : old) {
        if (e.type != Entry::Obj || (is && is->find(p))) continue;
        if (base_name(p).find(".so") == std::string::npos) continue;
        if (auto elf = read_elf(cfg_.root + p); elf && !elf->soname.empty()) libs.push_back(p);
    }
    if (libs.empty()) return keep;
    LinkMap map(cfg_, inst_, needed, {});
    auto ours = [&](const std::string& p) { return was.find(p) != nullptr; };
    // A library stays when a program outside the old package needs it, or another library that stays.
    std::map<const LinkMap::Obj*, std::vector<const LinkMap::Obj*>> used_by;
    std::set<const LinkMap::Obj*> mine, stay;
    for (auto& p : libs)
        if (auto* o = map.object(p)) mine.insert(o);
    for (auto& [p, e] : old) // libraries that were replaced under the same name can be in between
        if (e.type != Entry::Dir)
            if (auto* o = map.object(p); o && !o->soname.empty()) mine.insert(o);
    std::vector<const LinkMap::Obj*> todo;
    for (auto* o : mine) {
        used_by[o] = map.consumers(o->paths[0], ours);
        for (auto* c : used_by[o])
            if (!mine.contains(c) && !std::any_of(c->paths.begin(), c->paths.end(), ours) && stay.insert(o).second) todo.push_back(o);
    }
    while (!todo.empty()) {
        auto* user = todo.back();
        todo.pop_back();
        for (auto& [o, by] : used_by)
            if (std::find(by.begin(), by.end(), user) != by.end() && stay.insert(o).second) todo.push_back(o);
    }
    for (auto* o : stay) {
        // Every name of the file, and the links the old package had to it.
        bool file = false, link = false;
        std::set<std::string> names, links;
        for (auto& [p, e] : old) {
            if (e.type != Entry::Obj && e.type != Entry::Sym) continue;
            if (base_name(p) != o->soname && std::find(o->paths.begin(), o->paths.end(), p) == o->paths.end()) continue;
            if (map.object(p) != o) continue;
            bool again = is && is->find(p);
            if (e.type == Entry::Obj) names.insert(p), file = file || again;
            if (base_name(p) == o->soname) {
                if (e.type == Entry::Sym) links.insert(p);
                link = link || again;
            }
        }
        if ((file && link) || names.empty()) continue;
        keep.insert(names.begin(), names.end());
        keep.insert(links.begin(), links.end());
    }
    return keep;
}

// Removes preserved libraries that nothing uses any more.
void Merger::prune_preserved() {
    PreservedLibs reg(cfg_);
    if (reg.recs.empty()) return;
    std::vector<std::string> all;
    std::set<std::string> have;
    for (auto& [k, r] : reg.recs) {
        std::erase_if(r.paths, [&](auto& p) { return !exists(cfg_.root + p); });
        for (auto& p : r.paths) all.push_back(p), have.insert(p);
    }
    LinkMap map(cfg_, inst_, "", all);
    std::set<const LinkMap::Obj*> kept, needed;
    for (auto& p : all)
        if (auto* o = map.object(p)) kept.insert(o);
    std::vector<const LinkMap::Obj*> todo;
    auto used = [&](const LinkMap::Obj* lib, const LinkMap::Obj* by) {
        for (auto* q : map.providers(*by, lib->soname))
            if (!kept.contains(q)) return false; // it finds a regular one
        return true;
    };
    std::map<const LinkMap::Obj*, std::vector<const LinkMap::Obj*>> users;
    for (auto* o : kept)
        for (auto* c : map.consumers(o->paths[0], [](auto&) { return true; })) {
            if (c == o || !used(o, c)) continue;
            users[o].push_back(c);
            if (!kept.contains(c) && needed.insert(o).second) todo.push_back(o);
        }
    while (!todo.empty()) {
        auto* u = todo.back();
        todo.pop_back();
        for (auto& [o, by] : users)
            if (std::find(by.begin(), by.end(), u) != by.end() && needed.insert(o).second) todo.push_back(o);
    }
    std::set<std::string> gone;
    for (auto* o : kept)
        if (!needed.contains(o))
            for (auto& p : o->paths) gone.insert(p);
    for (auto& [k, r] : reg.recs)
        std::erase_if(r.paths, [&](auto& p) {
            auto* o = map.object(p);
            bool drop = gone.contains(p) || (o && !needed.contains(o));
            if (drop) {
                gone.insert(p);
                say("<<< !needed   " + p);
            }
            return drop;
        });
    for (auto& p : gone)
        if (have.contains(p)) unlink((cfg_.root + p).c_str());
    for (auto& [k, r] : reg.recs) { // the package that kept them forgets them
        auto v = inst_.versions(k.substr(0, k.find(':')));
        for (Pkg* p : v) drop_from_contents(*p, gone);
    }
    reg.save();
    if (!gone.empty()) env_update(true);
}

// ---- merging -----------------------------------------------------------------
bool Merger::merge(Job& j, const std::vector<Pkg*>& blocked) {
    Pkg& p = j.pkg;
    Lock lock(cfg_.host("/var/db/.pkg.portage_lockfile"), "the package database");
    inst_.refresh(cfg_);
    std::vector<Pkg*> leaving;
    for (Pkg* q : blocked)
        if (is_dir(q->dir)) leaving.push_back(q);
    std::string slot = std::string(p.slot), cat(p.category()), pf = p.pf();
    std::vector<Pkg*> old;
    for (Pkg* q : inst_.versions(p.cp))
        if (q->slot == p.slot || q->ver == p.ver) old.push_back(q);
    Pkg* previous = nullptr; // the one merged last
    long best = -1;
    std::vector<std::string> vers;
    for (Pkg* q : old) {
        long c = std::atol(read_file(q->dir + "COUNTER").value_or("0").c_str());
        if (c > best) best = c, previous = q;
        vers.push_back(q->ver);
    }
    j.replacing = join(vers);
    bool keep_libs = j.has("preserve-libs") && !j.restrict.contains(sv("preserve-libs"));

    std::string db = cfg_.host("/var/db/pkg"), final_dir = db + "/" + cat + "/" + pf, tmp = db + "/" + cat + "/-MERGING-" + pf;
    make_dirs(db + "/" + cat);
    mask_image(j);
    std::string bad;
    walk_tree(j.image, [&](const std::string& f, const struct stat&) {
        if (f.find_first_of("\n\r") != std::string::npos) bad = f;
    });
    if (!bad.empty()) {
        say(" * a file name has a line break in it, " + pf + " NOT merged: " + bad);
        return false;
    }
    std::vector<Pkg*> mine = old;
    mine.insert(mine.end(), leaving.begin(), leaving.end());
    if (collisions(j, mine)) return false;

    j.env_out = j.temp + "/environment.final";
    auto save_env = [&](const std::string& dir) {
        if (!exists(j.env_out)) return;
        if (run({"bzip2", "-9f", j.env_out})) fail("cannot pack the environment");
        struct stat st = {};
        if (stat((j.env_out + ".bz2").c_str(), &st)) fail_errno("no environment");
        st.st_mode = S_IFREG | 0644, st.st_uid = geteuid(), st.st_gid = getegid();
        clone_file(j.env_out + ".bz2", dir + "/environment.bz2.new", st);
        if (rename((dir + "/environment.bz2.new").c_str(), (dir + "/environment.bz2").c_str())) fail_errno("environment.bz2");
        unlink((j.env_out + ".bz2").c_str());
    };
    say(">>> Merging " + p.cpv() + " to " + (cfg_.root.empty() ? "/" : cfg_.root));
    if (!j.phase("preinst")) {
        say(" * pkg_preinst of " + p.cpv() + " failed, NOT merged");
        return false;
    }
    remove_tree(tmp);
    make_dirs(tmp);
    for (auto& f : list_all(j.info)) {
        struct stat st;
        if (lstat((j.info + "/" + f).c_str(), &st) || !S_ISREG(st.st_mode)) continue;
        st.st_uid = geteuid(), st.st_gid = getegid(), st.st_mode = S_IFREG | 0644;
        clone_file(j.info + "/" + f, tmp + "/" + f, st);
    }
    save_env(tmp);
    std::string counter = next_counter();
    write_file(tmp + "/COUNTER", counter, 0644);
    Contents now = copy(j, previous);
    std::set<std::string> kept;
    std::string needed = read_file(tmp + "/NEEDED.ELF.2").value_or("");
    if (keep_libs && previous) {
        Contents was = read_contents(previous->dir + "CONTENTS");
        kept = to_preserve(was, &now, needed);
        for (auto& f : kept) {
            say(">>> needed    " + f);
            now[f] = was[f];
            for (std::string d = dir_name(f); d != "/"; d = dir_name(d)) now.try_emplace(d);
        }
    }
    write_file(tmp + "/CONTENTS", format_contents(now), 0644);
    if (j.has("merge-sync")) sync();
    // The new version is in place; the old one lets go of what is left.
    Next next{&now, p.ver};
    for (Pkg* q : old) {
        if (!remove(*q, &next)) say(" * removing " + q->cpv() + " did not go well");
        inst_.remove(q);
        remove_tree(q->dir.substr(0, q->dir.size() - 1));
    }
    if (rename(tmp.c_str(), final_dir.c_str())) fail_errno("cannot record " + p.cpv());
    Pkg* me = inst_.add(cfg_, cat, pf);
    {
        PreservedLibs reg(cfg_);
        std::string k = std::string(p.cp) + ":" + slot;
        // Libraries kept from earlier versions that this package now installs itself are no longer special.
        for (auto& [rk, r] : reg.recs)
            std::erase_if(r.paths, [&](auto& f) { return now.contains(f) && !kept.contains(f); });
        if (!kept.empty()) {
            auto& r = reg.recs[k];
            std::set<std::string> all(kept);
            r = {p.cpv(), counter, {all.begin(), all.end()}};
        }
        reg.save();
    }
    for (Pkg* q : leaving) { // shared files belong to the new package now
        std::set<std::string> f;
        for (auto& [path, e] : now)
            if (e.type != Entry::Dir) f.insert(path);
        drop_from_contents(*q, f);
    }
    j.env_out = j.temp + "/environment.final";
    bool post = j.phase("postinst");
    if (me) save_env(final_dir);
    postinst_ok = post;
    if (!post) say(" * pkg_postinst of " + p.cpv() + " failed; the package is installed, but may need attention");
    bool libs = false;
    for (auto& [f, e] : now)
        if (e.type != Entry::Dir && f.find("/lib") != std::string::npos && base_name(f).find(".so") != std::string::npos) libs = true;
    env_update(libs || !old.empty());
    if (keep_libs || exists(cfg_.host("/var/lib/portage/preserved_libs_registry"))) prune_preserved();
    if (auto m = j.messages(); !m.empty() && tell) tell(p.cpv(), m);
    return true;
}

bool Merger::unmerge(Pkg& p) {
    Lock lock(cfg_.host("/var/db/.pkg.portage_lockfile"), "the package database");
    inst_.refresh(cfg_);
    if (!is_dir(p.dir)) return true; // somebody else did it
    bool ok = remove(p, nullptr);
    if (!ok) return false;
    std::string dir = p.dir.substr(0, p.dir.size() - 1);
    inst_.remove(&p);
    remove_tree(dir);
    rmdir(dir_name(dir).c_str());
    env_update(true);
    prune_preserved();
    return true;
}

bool Merger::remove(Pkg& p, const Next* next) {
    say(std::string(">>> Unmerging ") + p.cpv() + "...");
    Job j(ctx_, p, Job::InstalledPkg);
    j.root = cfg_.root;
    if (next) j.replaced_by = next->version;
    bool ok = true, scripts = exists(p.dir + "environment.bz2");
    j.prepare_dirs();
    if (scripts) j.use_environment(p.dir + "environment.bz2");
    if (scripts && j.defines("prerm") && !j.phase("prerm")) {
        ok = false;
        say(" * pkg_prerm of " + p.cpv() + " failed");
        if (!next) return false;
    }
    Contents files = read_contents(p.dir + "CONTENTS");
    std::vector<const Owner*> owned;
    std::optional<Owner> now;
    if (next) owned.push_back(&now.emplace(*next->contents, cfg_.root));
    std::string key = std::string(p.cp) + ":" + std::string(p.slot);
    {
        PreservedLibs reg(cfg_);
        auto it = reg.recs.find(key);
        if (!next && it != reg.recs.end() && it->second.cpv == p.cpv()) reg.recs.erase(it), reg.save();
    }
    if (!next && j.has("preserve-libs")) {
        auto keep = to_preserve(files, nullptr, "");
        if (!keep.empty()) {
            PreservedLibs reg(cfg_);
            reg.recs[key] = {p.cpv(), std::string(trim(read_file(p.dir + "COUNTER").value_or("0"))), {keep.begin(), keep.end()}};
            reg.save();
            for (auto& f : keep) say(">>> needed    " + f), files.erase(f);
        }
    }
    // Other installed slots may share files, too.
    std::deque<Contents> others;
    std::deque<Owner> other_owners;
    for (Pkg* q : inst_.versions(p.cp))
        if (q != &p && q->slot == p.slot) {
            others.push_back(read_contents(q->dir + "CONTENTS"));
            other_owners.emplace_back(others.back(), cfg_.root);
            owned.push_back(&other_owners.back());
        }
    remove_files(files, owned, j);
    if (scripts && j.defines("postrm") && !j.phase("postrm")) {
        ok = false;
        say(" * pkg_postrm of " + p.cpv() + " failed");
    }
    if (auto m = j.messages(); !m.empty() && tell) tell(p.cpv(), m);
    j.clean();
    return ok || next;
}

void Merger::remove_files(const Contents& files, const std::vector<const Owner*>& owned, Job& j) {
    Protect protect(cfg_.root, cfg_.get("CONFIG_PROTECT"), cfg_.get("CONFIG_PROTECT_MASK"));
    std::vector<std::string> ignore;
    each_word(j.vars["UNINSTALL_IGNORE"], [&](sv w) { ignore.emplace_back(w); });
    bool orphans = j.has("unmerge-orphans");
    Owner self(files, cfg_.root);
    std::vector<std::pair<std::string, std::pair<dev_t, ino_t>>> dirs;
    std::map<std::pair<dev_t, ino_t>, std::vector<std::string>> kept_links;
    std::set<std::string> forget;
    auto gone = [&](const std::string& p, const struct stat& st) {
        std::string f = cfg_.root + p;
        if (!S_ISLNK(st.st_mode)) chmod(f.c_str(), 0); // nothing may keep a set-uid file through a hard link
        if (unlink(f.c_str())) say("!!! cannot remove " + f + ": " + std::strerror(errno));
    };
    for (auto it = files.rbegin(); it != files.rend(); ++it) {
        auto& [p, e] = *it;
        std::string f = cfg_.root + p;
        struct stat l, s;
        if (lstat(f.c_str(), &l)) continue;
        bool reach = !stat(f.c_str(), &s), link = S_ISLNK(l.st_mode), to_dir = link && reach && S_ISDIR(s.st_mode);
        if (std::any_of(ignore.begin(), ignore.end(), [&](auto& g) { return !fnmatch(g.c_str(), p.c_str(), 0); })) continue;
        if (link && (p == "/lib" || p == "/usr/lib" || p == "/usr/local/lib")) continue;
        if (std::any_of(owned.begin(), owned.end(), [&](auto* o) { return o->find(p) != nullptr; })) continue;
        forget.insert(p);
        if (orphans && !S_ISDIR(l.st_mode) && !to_dir && !protect.covers(f)) {
            gone(p, l);
            continue;
        }
        if ((e.type == Entry::Obj || e.type == Entry::Sym) && l.st_mtime != e.mtime) continue; // changed by someone
        if (e.type == Entry::Dir && !link) {
            if (S_ISDIR(l.st_mode)) dirs.push_back({p, {l.st_dev, l.st_ino}});
        } else if (e.type == Entry::Sym || e.type == Entry::Dir) {
            if (!link) continue;
            if (to_dir) { // other packages may have installed files through this link
                bool ours = true;
                for (auto& n : list_all(f)) {
                    struct stat c;
                    if (!self.find(p + "/" + n)) ours = false;
                    else if (!lstat((f + "/" + n).c_str(), &c) && !S_ISREG(c.st_mode)) ours = false;
                }
                if (!ours) {
                    kept_links[{s.st_dev, s.st_ino}].push_back(p);
                    continue;
                }
            }
            gone(p, l);
        } else if (e.type == Entry::Obj) {
            if (S_ISREG(l.st_mode) && md5_file(f) == e.md5) gone(p, l);
        }
    }
    for (auto& [p, id] : dirs) {
        std::string f = cfg_.root + p;
        if (p.ends_with("/info")) { // an index of nothing
            auto n = list_all(f);
            if (!n.empty() && std::all_of(n.begin(), n.end(), [](auto& x) { return x == "dir" || x.starts_with("dir.") || x.starts_with(".keepinfodir"); }))
                for (auto& x : n) unlink((f + "/" + x).c_str());
        }
        if (rmdir(f.c_str())) continue;
        if (auto k = kept_links.find(id); k != kept_links.end()) {
            for (auto& x : k->second) unlink((cfg_.root + x).c_str());
            kept_links.erase(k);
        }
    }
    for (auto& [id, v] : kept_links)
        for (auto& p : v) say(" * the link " + p + " stays, because files of other packages are reached through it");
    // Turned-down proposals for files that are gone need not be remembered.
    std::string mem = cfg_.host("/var/lib/portage/config");
    if (auto t = read_file(mem)) {
        std::string s;
        each_line(*t, [&](sv l) {
            size_t c = l.rfind(' ');
            if (!l.empty() && (c == sv::npos || !forget.contains(std::string(l.substr(0, c))))) s += std::string(l) + "\n";
        });
        if (s != *t) write_file(mem, s, 0644);
    }
}
} // namespace rp
