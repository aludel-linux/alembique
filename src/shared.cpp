// Finished builds shared between computers. A build is found by a digest of everything that went into it, so a hit is
// what building here would have given. There is no server: a place is a directory, or an address that serves one.
#include "extras.hpp"

#include "hash.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <shared_mutex>
#include <unistd.h>

namespace rp {
namespace {
std::vector<std::string> list_of(const std::string& s) {
    std::vector<std::string> r;
    each_word(s, [&](sv w) {
        while (w.size() > 1 && w.ends_with("/")) w.remove_suffix(1);
        r.emplace_back(w);
    });
    return r;
}
std::string sha(sv s) { return digest(s, SHA256).sha256; }
std::string place(const std::string& key) { return key.substr(0, 2) + "/" + key; }
// Nobody but root, or whoever runs this, could have put something there.
bool guarded(std::string dir) {
    dir = real_path(dir);
    if (dir.empty()) return false;
    for (;; dir = dir_name(dir)) {
        struct stat st;
        if (stat(dir.empty() ? "/" : dir.c_str(), &st)) return false;
        if (st.st_uid != 0 && st.st_uid != geteuid()) return false;
        if ((st.st_mode & 022) && !(st.st_mode & S_ISVTX)) return false;
        if (dir.empty() || dir == "/") return true;
    }
}
} // namespace

SharedCache::SharedCache(const Context& c) : ctx_(c), from_(list_of(c.cfg.get("ALM_CACHE"))), to_(list_of(c.cfg.get("ALM_CACHE_WRITE"))) {
    for (auto* v : {&from_, &to_})
        for (auto& x : *v)
            if (!x.starts_with("/") && (v == &to_ || x.find("://") == std::string::npos)) fail(x + ": a shared cache is a directory" + (v == &to_ ? " when written to" : " or an address"));
}
std::string SharedCache::gpg_home() const { return ctx_.cfg.get("ALM_CACHE_GPG_HOME", ctx_.cfg.get("BINPKG_GPG_VERIFY_GPG_HOME", "/etc/portage/gnupg")); }
std::string SharedCache::key(const std::string& inputs) { return sha(inputs); }

std::string SharedCache::inputs(Job& j) const {
    const Config& c = ctx_.cfg;
    if (j.kind != Job::Source || j.properties.contains(sv("live")) || j.restrict.contains(sv("bindist"))) return {};
    if (!j.root.empty() || !j.installed || j.tools) return {}; // cross builds have two systems to describe
    if (!j.ebuild.ends_with(".ebuild")) return {}; // of other recipes not everything they read is known here
    std::string r = "alm-shared-cache 1\n";
    auto put = [&](const std::string& k, const std::string& v) { r += k + " " + v + "\n"; };
    put("package", j.pkg.cpv() + ":" + std::string(j.pkg.slot) + "/" + std::string(j.pkg.subslot));
    put("eapi", std::string(j.pkg.eapi));
    put("use", squeeze(j.use));
    auto var = [&](const char* n) {
        auto it = j.vars.find(sv(n));
        return it == j.vars.end() ? c.get(n) : it->second;
    };
    std::string flags;
    for (const char* n : {"ARCH", "CHOST", "CBUILD", "CTARGET", "CFLAGS", "CXXFLAGS", "CPPFLAGS", "FFLAGS", "FCFLAGS", "LDFLAGS", "RUSTFLAGS", "GOFLAGS", "EXTRA_ECONF",
                          "EXTRA_EMAKE", "MYCMAKEARGS", "MYMESONARGS", "CC", "CXX", "LD", "AR", "INSTALL_MASK", "PKG_INSTALL_MASK", "PORTAGE_COMPRESS", "PORTAGE_COMPRESS_FLAGS",
                          "PORTAGE_STRIP_FLAGS", "BRANDING_OS_NAME", "BRANDING_OS_PRETTY_NAME", "BRANDING_OS_BUG_REPORT_URL", "LINGUAS", "L10N", "CPU_FLAGS_X86", "VIDEO_CARDS", "INPUT_DEVICES"})
        if (auto v = squeeze(var(n)); !v.empty()) put(n, v), flags += v + " ";
    if (flags.find("native") != std::string::npos) { // means something else on every processor
        std::string cpu;
        if (auto t = read_file("/proc/cpuinfo")) each_line(sv(*t).substr(0, t->find("\n\n")), [&](sv l) {
            for (const char* k : {"vendor_id", "cpu family", "model", "stepping", "flags", "Features", "CPU implementer", "CPU part"})
                if (l.starts_with(k) && (l[std::strlen(k)] == '\t' || l[std::strlen(k)] == ':' || l[std::strlen(k)] == ' ')) cpu += squeeze(l) + "\n";
        });
        put("processor", sha(cpu));
    }
    for (const char* f : {"nostrip", "splitdebug", "compressdebug", "installsources", "noman", "nodoc", "noinfo", "dedupdebug", "test"})
        if (j.has(f)) put("feature", f);
    // The recipe with all it reads.
    auto files = recipe_of(j.ebuild);
    for (auto& [n, t] : files) put("recipe " + n, sha(t));
    std::set<std::string> eclasses;
    auto used = words(j.pkg.meta("_eclasses_")); // name, digest, name, digest ...
    for (size_t i = 0; i < used.size(); i += 2) eclasses.emplace(used[i]);
    each_word(j.pkg.meta("INHERITED"), [&](sv w) { eclasses.emplace(w); });
    each_word(j.pkg.meta("INHERIT"), [&](sv w) { eclasses.emplace(w); });
    auto dirs = c.eclass_dirs(j.pkg.repo);
    for (auto& e : eclasses)
        for (auto& d : dirs)
            if (auto t = read_file(d + "/" + e + ".eclass")) {
                put("eclass " + e, sha(*t));
                break;
            }
    auto manifest = read_manifest(dir_name(j.ebuild) + "/Manifest");
    for (auto& s : j.sources) {
        auto it = manifest.find(s.name);
        if (it == manifest.end() || it->second.sums.empty()) return {}; // no telling what it is
        std::string sums;
        for (auto& [k, v] : it->second.sums) sums += " " + k + " " + v;
        put("source " + s.name, std::to_string(it->second.size) + sums);
    }
    for (auto& f : c.bashrcs(j.pkg))
        if (auto t = read_file(f)) put("bashrc", sha(*t));
    std::string pn(j.pkg.cp), slot(j.pkg.slot);
    for (auto& p : {pn, pn + ":" + slot, pn + "-" + j.pkg.ver, pn + "-" + std::string(strip_revision(j.pkg.ver)), pn + "-" + j.pkg.ver + ":" + slot}) {
        std::string d = c.conf("/etc/portage/patches/") + p;
        for (auto& f : list_all(d)) put("patch " + f, sha(read_file(d + "/" + f).value_or("")));
    }
    // What it is built with: its dependencies with all they need, and the tools that are always there.
    std::set<std::string> with;
    std::set<const Pkg*> seen;
    std::vector<std::pair<Pkg*, bool>> todo;
    std::lock_guard one(ctx_.config_lock); // dependencies are read when they are first asked for
    std::shared_lock g(j.installed->lock);
    auto needs = [&](const Pkg& p, std::initializer_list<DepClass> classes) {
        for (auto k : classes) {
            Dep own;
            const Dep* d;
            if (&p == &j.pkg) own = parse_dep(p.dep_text[k]), d = &own;
            else d = &deps_of(const_cast<Pkg&>(p), k);
            std::function<void(uint32_t)> look = [&](uint32_t at) {
                children(*d, at, [&](uint32_t i) {
                    auto& n = d->nodes[i];
                    if (n.kind != DepNode::Leaf) {
                        if ((n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) || flag_on(c, p, n.text) == (n.kind == DepNode::IfUse)) look(i);
                        return;
                    }
                    if (n.atom < 0 || d->atoms[n.atom].blocker) return;
                    for (Pkg* q : j.installed->versions(d->atoms[n.atom].cp))
                        if (matches(c, *q, d->atoms[n.atom], &p, false, true) && seen.insert(q).second) todo.emplace_back(q, true);
                });
            };
            look(0);
        }
    };
    needs(j.pkg, {DEPEND, BDEPEND, RDEPEND});
    for (const char* t : {"sys-devel/gcc", "llvm-core/clang", "sys-devel/binutils", "sys-libs/glibc", "sys-libs/musl", "sys-kernel/linux-headers", "dev-build/make", "dev-build/libtool"})
        for (Pkg* q : j.installed->versions(t))
            if (seen.insert(q).second) todo.emplace_back(q, true);
    while (!todo.empty()) {
        Pkg* q = todo.back().first;
        todo.pop_back();
        std::vector<std::string> on;
        for (auto& f : q->flags)
            if (f.on) on.emplace_back(f.name);
        with.insert(q->cpv() + ":" + std::string(q->slot) + "/" + std::string(q->subslot) + " " + join(on));
        needs(*q, {RDEPEND});
    }
    for (auto& w : with) put("with", w);
    return r;
}

std::string SharedCache::find(const std::string& key, const std::string& cpv, Fetcher& f, const std::string& log, std::string& why_not) const {
    std::string keep = ctx_.cfg.conf("/var/cache/alembique-shared/");
    for (auto& from : from_) {
        bool here = from.starts_with("/");
        std::string base = from + "/" + place(key), info, dir = here ? base : keep + key;
        if (here) {
            if (!exists(base + "/info")) continue;
        } else {
            make_dirs(dir);
            unlink((dir + "/info").c_str()), unlink((dir + "/info.asc").c_str());
            if (!f.download(base + "/info", dir + "/info", log)) {
                remove_tree(dir);
                continue;
            }
        }
        struct Clean {
            std::string dir;
            ~Clean() {
                if (!dir.empty()) remove_tree(dir);
            }
        } clean{here ? "" : dir};
        // Who says that this is the result? Someone whose key is trusted, or root on this computer.
        if (!here || !guarded(base)) {
            if (!here && !f.download(base + "/info.asc", dir + "/info.asc", log)) {
                why_not = from + ": " + cpv + " is not signed";
                continue;
            }
            if (!exists(dir + "/info.asc")) {
                why_not = from + ": " + cpv + " is not signed, and others can write there";
                continue;
            }
            // The text that was signed is what gpg returns; the file beside it does not count.
            Spawn s;
            s.argv = {"gpg", "--homedir", gpg_home(), "--batch", "--no-tty", "--status-fd", "2", "--decrypt", dir + "/info.asc"};
            std::string status = ctx_.cfg.conf("/var/cache/alembique-shared-status.") + std::to_string(getpid()) + "." + key.substr(0, 12);
            make_dirs(dir_name(status));
            int fd = open(status.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (fd < 0) fail_errno("cannot write " + status);
            s.err = fd;
            auto r = capture(s);
            close(fd);
            std::string t = read_file(status).value_or("");
            unlink(status.c_str());
            auto said = [&](const char* x) { return t.find(std::string("[GNUPG:] ") + x) != std::string::npos; };
            if (r.status || !said("GOODSIG") || !said("VALIDSIG") || !(said("TRUST_FULLY") || said("TRUST_ULTIMATE"))) {
                why_not = from + ": the signature of " + cpv + " is not valid, or its key is not trusted in " + gpg_home();
                continue;
            }
            info = r.out;
        } else {
            info = read_file(base + "/info").value_or("");
        }
        std::map<std::string, std::string> v;
        each_line(info, [&](sv l) {
            if (size_t sp = l.find(' '); sp != sv::npos) v[std::string(l.substr(0, sp))] = l.substr(sp + 1);
        });
        if (v["key"] != key || v["package"] != cpv || v["file"].empty() || v["file"].find('/') != std::string::npos || v["file"][0] == '.' || !v["file"].ends_with(".gpkg.tar") || v["sha512"].size() != 128) {
            why_not = from + ": the record of " + cpv + " is about something else";
            continue;
        }
        ManifestEntry e;
        e.size = std::strtoull(v["size"].c_str(), nullptr, 10), e.sums["SHA512"] = v["sha512"];
        std::string file = dir + "/" + v["file"], to = keep + key + ".gpkg.tar";
        if (!here && !f.download(base + "/" + v["file"], file, log)) {
            why_not = "cannot get " + base + "/" + v["file"];
            continue;
        }
        // Checked is the copy that will be used, so nobody can exchange it afterwards.
        make_dirs(keep);
        struct stat st;
        if (stat(file.c_str(), &st)) {
            why_not = file + " is not there";
            continue;
        }
        st.st_uid = geteuid(), st.st_gid = getegid(), st.st_mode = S_IFREG | 0644;
        unlink(to.c_str());
        clone_file(file, to, st);
        if (auto why = check_file(to, e); !why.empty()) {
            unlink(to.c_str());
            why_not = from + ": " + v["file"] + ": " + why;
            continue;
        }
        return to;
    }
    return {};
}

std::string SharedCache::add(const std::string& inputs, const std::string& cpv, const std::string& file) const {
    std::string k = key(inputs), id = ctx_.cfg.get("ALM_CACHE_KEY"), wrong;
    auto d = digest_file(file, SHA512);
    if (!d) return "cannot read " + file;
    std::string name = base_name(cpv) + ".gpkg.tar";
    std::string info = "key " + k + "\npackage " + cpv + "\nfile " + name + "\nsize " + std::to_string(d->size) + "\nsha512 " + d->sha512 + "\ntime " + std::to_string(std::time(nullptr)) + "\n";
    for (auto& to : to_) try {
            std::string dir = to + "/" + place(k), tmp = to + "/.new." + std::to_string(getpid()) + "." + k.substr(0, 12);
            if (exists(dir + "/info")) continue; // the first one stays
            remove_tree(tmp);
            make_dirs(tmp);
            struct stat st;
            if (stat(file.c_str(), &st)) fail_errno(file);
            st.st_uid = geteuid(), st.st_gid = getegid(), st.st_mode = S_IFREG | 0644;
            clone_file(file, tmp + "/" + name, st);
            write_file(tmp + "/inputs", inputs);
            write_file(tmp + "/info", info);
            if (!id.empty()) {
                Spawn s;
                s.argv = {"gpg", "--batch", "--no-tty", "--yes", "--local-user", id, "--armor", "--output", tmp + "/info.asc", "--sign", tmp + "/info"};
                if (auto h = ctx_.cfg.get("ALM_CACHE_SIGN_HOME"); !h.empty()) s.argv.insert(s.argv.begin() + 1, {"--homedir", h});
                if (run(s)) fail("gpg could not sign with " + id);
            }
            make_dirs(dir_name(dir));
            remove_tree(dir);
            if (rename(tmp.c_str(), dir.c_str())) {
                remove_tree(tmp);
                if (!exists(dir + "/info")) fail_errno("cannot write " + dir);
            }
        } catch (const std::exception& e) {
            wrong += (wrong.empty() ? "" : "; ") + to + ": " + e.what();
        }
    return wrong;
}
} // namespace rp
