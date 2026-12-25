#include "build.hpp"
#include "extras.hpp"

#include "commands.hpp"
#include "hash.hpp"
#include "resolver.hpp"
#include "version.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fnmatch.h>
#include <grp.h>
#include <map>
#include <poll.h>
#include <pwd.h>
#include <set>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace rp {
// ---- shared by all builds ----------------------------------------------------
Context::Context(const Config& c) : cfg(c), root(geteuid() == 0) {
    self = real_path("/proc/self/exe");
    if (auto* p = getpwnam("portage")) {
        uid = p->pw_uid, gid = p->pw_gid;
        int n = 64;
        groups.resize(n);
        if (getgrouplist("portage", gid, groups.data(), &n) < 0) n = 1, groups[0] = gid;
        groups.resize(n);
    }
    tmp = cfg.host(cfg.get("PORTAGE_TMPDIR", "/var/tmp")) + "/portage";
    each_word(cfg.get("PORTAGE_RO_DISTDIRS"), [&](sv d) { ro_distdirs.emplace_back(d); });
    if (const char* d = getenv("PORTAGE_RO_DISTDIRS"); d && ro_distdirs.empty()) each_word(d, [&](sv w) { ro_distdirs.emplace_back(w); });
}
Context::~Context() {
    if (!runtime_.empty()) {
        try {
            remove_tree(runtime_);
        } catch (...) {}
    }
}
const std::string& Context::runtime() const {
    std::lock_guard g(lock_);
    if (!runtime_.empty()) return runtime_;
    std::string base = root ? tmp : std::string();
    if (base.empty()) {
        const char* t = getenv("TMPDIR");
        base = t && *t ? t : "/tmp";
    } else {
        make_dirs(tmp, 0775);
        if (chown(tmp.c_str(), uid, gid)) {}
    }
    std::string d = base + "/.alm-XXXXXX";
    if (!mkdtemp(d.data())) fail_errno("cannot create a directory in " + base);
    chmod(d.c_str(), 0755);
    write_file(d + "/ebuild.bash", ebuild_script(), 0755);
    write_file(d + "/exheres.bash", exheres_script(), 0755);
    make_dirs(d + "/bin");
    make_dirs(d + "/empty");
    for (auto& h : helper_names())
        if (symlink(self.c_str(), (d + "/bin/" + h).c_str())) fail_errno("cannot link " + h);
    return runtime_ = d;
}

static std::string read_eapi(const std::string& ebuild) {
    auto t = read_file(ebuild);
    std::string r = "0";
    bool done = !t;
    if (t) each_line(*t, [&](sv l) {
        l = trim(l);
        if (done || l.empty() || l[0] == '#') return;
        done = true;
        if (!l.starts_with("EAPI=")) return;
        l.remove_prefix(5);
        if (!l.empty() && (l[0] == '"' || l[0] == '\'')) l = l.substr(1, l.find(l[0], 1) - 1);
        else l = l.substr(0, l.find_first_of(" \t#"));
        r = l;
    });
    return r;
}
// PN, PV and the rest from a package's name and version.
static void name_vars(Env& e, const std::string& cat, const std::string& pn, const std::string& ver) {
    std::string pv(strip_revision(ver)), pr = pv.size() < ver.size() ? ver.substr(pv.size() + 1) : "r0";
    e["CATEGORY"] = cat;
    e["PN"] = pn;
    e["PV"] = pv;
    e["PR"] = pr;
    e["PVR"] = ver;
    e["P"] = pn + "-" + pv;
    e["PF"] = pn + "-" + ver;
}

std::optional<std::string> Context::metadata(const std::string& ebuild, int repo, bool keep) const {
    std::string pf = base_name(ebuild), cp_dir = dir_name(ebuild), cat = base_name(dir_name(cp_dir));
    auto from = cfg.repos[repo].exheres ? exheres::origin(ebuild) : std::nullopt;
    std::string orig_pn, orig_pv;
    if (from) {
        std::string cp = cfg.repos[repo].target.name(cat + "/" + from->pn);
        cat = cp.substr(0, cp.find('/'));
        pf = cp.substr(cat.size() + 1) + "-" + exheres::version(from->ver) + ".ebuild";
    }
    pf.resize(pf.size() - 7);
    auto pv = split_pf(pf);
    if (!pv) return {};
    std::string eapi = from ? "8" : read_eapi(ebuild);
    if (eapi.size() != 1 || eapi[0] < '0' || eapi[0] > '9') return "EAPI=" + eapi + "\nSLOT=0\n";
    int p[2];
    if (pipe2(p, O_CLOEXEC)) fail_errno("pipe");
    Env e;
    name_vars(e, cat, std::string(pv->first), std::string(pv->second));
    e["EAPI"] = eapi;
    e["EBUILD"] = ebuild;
    e["EBUILD_PHASE"] = "depend";
    e["PATH"] = runtime() + "/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    e["LC_ALL"] = "C.UTF-8";
    e["PORTAGE_REPO_NAME"] = cfg.repos[repo].name;
    e["__RP_DIR"] = runtime();
    e["__RP_SELF"] = self;
    e["__RP_ECLASS_DIRS"] = join(from ? cfg.exlib_dirs(repo, ebuild) : cfg.eclass_dirs(repo), "\n");
    e["__RP_META_FD"] = "9";
    if (from) {
        name_vars(e, from->category, from->pn, from->ver);
        e["CHOST"] = cfg.repos[repo].target.chost;
        e["DEFAULT_ABI"] = cfg.get("DEFAULT_ABI");
        e["LIBDIR_" + cfg.get("DEFAULT_ABI", "default")] = cfg.get("LIBDIR_" + cfg.get("DEFAULT_ABI"), "lib");
        e["__RP_FORMAT"] = "exheres";
        e["__RP_LAYOUT"] = cfg.repos[repo].cross ? "cross" : "gentoo";
        e["__RP_REPODIR"] = cfg.repos[repo].path;
    }
    Spawn s;
    s.argv = {"/bin/bash", "--norc", "--noprofile", runtime() + "/ebuild.bash", "depend"};
    s.env = &e;
    s.fds = {{p[1], 9}};
    if (root && uid) s.drop = true, s.uid = uid, s.gid = gid, s.groups = groups;
    pid_t c = spawn(s);
    close(p[1]);
    std::string out;
    char buf[8192];
    for (ssize_t n; (n = read(p[0], buf, sizeof buf)) != 0;) {
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) break;
        out.append(buf, n);
    }
    close(p[0]);
    if (wait_for(c) || out.empty()) return {};
    // Turn it into a cache entry: which eclasses it came from, and their digests.
    std::string text, inherited, own = cfg.repos[repo].sys_path;
    if (from) {
        std::map<std::string, std::string> raw;
        sv rest = out;
        while (!rest.empty()) {
            size_t a = rest.find('\0'), b = a == sv::npos ? a : rest.find('\0', a + 1);
            if (b == sv::npos) break;
            raw.emplace(rest.substr(0, a), rest.substr(a + 1, b - a - 1));
            rest.remove_prefix(b + 1);
        }
        if (!raw.contains("END")) return {};
        std::vector<std::string> notes;
        try {
            text = exheres::translate(raw, *from, cfg.repos[repo].target, &notes);
        } catch (const std::exception& x) {
            std::fprintf(stderr, "%s: %s\n", ebuild.c_str(), x.what());
            return {};
        }
        if (getenv("ALM_NOTES"))
            for (auto& n : notes) std::fprintf(stderr, "%s\n", n.c_str());
        inherited = raw["INHERITED"];
    } else each_line(out, [&](sv l) {
        if (l.starts_with("INHERITED=")) inherited = l.substr(10);
        else if (!l.empty()) text += std::string(l) + "\n";
    });
    std::set<std::string> names;
    each_word(inherited, [&](sv w) { names.emplace(w); });
    auto exlibs = from ? cfg.exlib_dirs(repo, ebuild) : std::vector<std::string>();
    if (!names.empty()) {
        text += "_eclasses_=";
        bool first = true;
        for (auto& n : names)
            for (auto& d : from ? std::vector<std::string>(exlibs.rbegin(), exlibs.rend()) : cfg.eclass_dirs(repo)) {
                std::string x = from ? ".exlib" : "", f = d + "/" + n + (from ? x : ".eclass"), md5 = md5_file(f);
                if (md5.empty()) continue;
                text += (first ? "" : "\t") + n + x + "\t" + d.substr(cfg.root.size()) + "\t" + md5;
                first = false;
                break;
            }
        text += "\n";
    }
    text += "_md5_=" + md5_file(ebuild) + "\n";
    if (root && keep) {
        std::string f = cfg.host("/var/cache/edb/dep") + own + "/" + cat + "/" + pf;
        try {
            make_dirs(dir_name(f), 0775);
            write_file(f, text, 0664);
        } catch (const std::exception&) {} // only a cache
    }
    return text;
}

// ---- one package -------------------------------------------------------------
Job::Job(const Context& x, Pkg& p, Kind k) : ctx(x), cfg(x.cfg), pkg(p), kind(k) {
    std::lock_guard guard(ctx.config_lock);
    if (k == Source) cfg.compute_flags(pkg);
    vars = cfg.package_vars(pkg);
    each_word(vars["FEATURES"], [&](sv w) { features.emplace(w); });
    std::string pf = pkg.pf(), cat(pkg.category());
    tmp = ctx.tmp;
    if (auto t = vars.find("PORTAGE_TMPDIR"); t != vars.end() && !t->second.empty() && t->second != cfg.get("PORTAGE_TMPDIR")) tmp = cfg.host(t->second) + "/portage";
    dir = tmp + "/" + cat + "/" + pf;
    if (k == InstalledPkg) dir += ".unmerge";
    work = dir + "/work", temp = dir + "/temp", image = dir + "/image", info = dir + "/build-info", home = dir + "/homedir";
    log = temp + "/build.log";
    if (k == Source) {
        ebuild = cfg.ebuild_path(pkg);
        std::set<std::string> on;
        for (auto& f : pkg.flags)
            if (f.on) on.emplace(f.name);
        for (auto& f : cfg.implicit_flags())
            if (!pkg.flag(f) && cfg.implicit_flag(f).value_or(false)) on.insert(f);
        for (auto& f : on) use += (use.empty() ? "" : " ") + f;
        each_word(reduced(pkg.meta("RESTRICT"), false, nullptr), [&](sv w) { restrict.emplace(w); });
        each_word(reduced(pkg.meta("PROPERTIES"), false, nullptr), [&](sv w) { properties.emplace(w); });
        sources = source_files(*this, pkg.meta("SRC_URI"));
        for (auto& f : sources) a += (a.empty() ? "" : " ") + f.name;
        if (pkg.repo >= 0 && cfg.repos[pkg.repo].exheres)
            origin_ = std::string(cfg.repos[pkg.repo].cross ? "cross " : "gentoo ") + std::string(pkg.meta("EXHERES"));
    } else {
        use = squeeze(pkg.use);
        ebuild = pkg.dir + pf + ".ebuild";
    }
}
bool Job::defines(sv phase) const {
    std::string d = kind == Source ? std::string(pkg.meta("DEFINED_PHASES")) : read_file(kind == Binary ? info + "/DEFINED_PHASES" : pkg.dir + "DEFINED_PHASES").value_or("");
    bool r = false;
    each_word(d, [&](sv w) { r = r || w == phase; });
    return r;
}

std::string Job::reduced(sv text, bool atoms, const Installed* inst) const {
    Dep d = atoms ? parse_dep(text) : parse_words(text);
    if (!d.ok) return squeeze(text);
    std::function<std::vector<std::string>(uint32_t)> go = [&](uint32_t g) {
        std::vector<std::string> out;
        children(d, g, [&](uint32_t i) {
            auto& n = d.nodes[i];
            if (n.kind == DepNode::Leaf) {
                if (!atoms) {
                    out.push_back(n.text);
                    return;
                }
                Atom a = d.atoms[n.atom];
                std::vector<UseDep> u;
                for (auto& x : a.use) {
                    bool on = flag_on(cfg, pkg, x.flag);
                    UseDep y = x;
                    if (x.kind == UseDep::IfOn) {
                        if (!on) continue;
                        y.kind = UseDep::On;
                    } else if (x.kind == UseDep::IfOff) {
                        if (on) continue;
                        y.kind = UseDep::Off;
                    } else if (x.kind == UseDep::Same) y.kind = on ? UseDep::On : UseDep::Off;
                    else if (x.kind == UseDep::Opposite) y.kind = on ? UseDep::Off : UseDep::On;
                    u.push_back(y);
                }
                a.use = std::move(u);
                if (inst && a.slot_op == '=' && a.subslot.empty() && !a.blocker) {
                    // Remember which slot and subslot this build used.
                    Pkg* best = nullptr;
                    for (Pkg* q : inst->versions(a.cp))
                        if (matches(cfg, *q, a, nullptr, true) && (!best || vercmp(q->ver, best->ver) > 0)) best = q;
                    if (best) a.slot = best->slot, a.subslot = best->subslot;
                }
                out.push_back(a.str());
                return;
            }
            if (n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) {
                if (flag_on(cfg, pkg, n.text) != (n.kind == DepNode::IfUse)) return;
                auto s = go(i);
                if (g && d.nodes[g].kind != DepNode::All && d.nodes[g].kind != DepNode::IfUse && d.nodes[g].kind != DepNode::IfNotUse && s.size() > 1)
                    out.push_back("( " + join(s) + " )");
                else out.insert(out.end(), s.begin(), s.end());
                return;
            }
            auto s = go(i);
            if (s.empty()) return;
            if (n.kind == DepNode::All) {
                bool plain = !g || d.nodes[g].kind == DepNode::All || d.nodes[g].kind == DepNode::IfUse || d.nodes[g].kind == DepNode::IfNotUse;
                if (plain || s.size() == 1) out.insert(out.end(), s.begin(), s.end());
                else out.push_back("( " + join(s) + " )");
                return;
            }
            if (s.size() == 1 && n.kind == DepNode::AnyOf) out.push_back(s[0]);
            else out.push_back((n.kind == DepNode::AnyOf ? "|| ( " : n.kind == DepNode::ExactlyOne ? "^^ ( " : "?? ( ") + join(s) + " )");
        });
        return out;
    };
    return join(go(0));
}

void Job::prepare_dirs() {
    InRam::leave(dir);
    remove_tree(dir);
    make_dirs(tmp, 0775);
    make_dirs(dir_name(dir), 0775);
    in_ram = InRam::enter(cfg, dir, ram_need, ram_measured);
    make_dirs(dir, 0755);
    for (auto* d : {&work, &temp, &home}) {
        make_dirs(*d, d == &work ? std::strtol(cfg.get("PORTAGE_WORKDIR_MODE", "0700").c_str(), nullptr, 8) : 0700);
        if (ctx.root && ctx.uid && chown(d->c_str(), ctx.uid, ctx.gid)) fail_errno("chown " + *d);
        if (d != &work) chmod(d->c_str(), 0770);
    }
    for (auto& d : {info, dir + "/empty", dir + "/distdir", image, temp + "/logging"}) make_dirs(d);
    if (ctx.root && ctx.uid && chown((temp + "/logging").c_str(), ctx.uid, ctx.gid)) fail_errno("chown logging");
    // Some call dodoc while they configure (glib does): it must not fail, and install() starts with an empty one of root's.
    if (ctx.root && ctx.uid && chown(image.c_str(), ctx.uid, ctx.gid)) fail_errno("chown image");
    chmod((temp + "/logging").c_str(), 02775);
    if (ctx.root && chown(info.c_str(), 0, ctx.gid)) {}
    chmod(info.c_str(), 02775);
    write_file(log, "", 0664);
    if (ctx.root && ctx.uid && chown(log.c_str(), ctx.uid, ctx.gid)) fail_errno("chown " + log);
    if (kind != Source) return;
    std::string files = dir_name(ebuild) + "/files";
    if (symlink(files.c_str(), (dir + "/files").c_str())) fail_errno("cannot link " + files);
    if (!origin_.empty() && properties.contains(sv("live")))
        // Checkouts are kept from one build to the next, where the recipes look for them.
        for (const char* n : {"scm", "cargo-home", "go"}) {
            std::string to = ctx.distdir() + "/exherbo/" + n;
            make_dirs(to, 0775);
            if (ctx.root && ctx.uid && (chown(dir_name(to).c_str(), ctx.uid, ctx.gid) || chown(to.c_str(), ctx.uid, ctx.gid))) fail_errno("chown " + to);
            if (symlink(to.c_str(), (dir + "/distdir/" + n).c_str())) fail_errno("cannot link " + to);
        }
    for (auto& f : sources) {
        std::string from = ctx.distdir() + "/" + f.name;
        if (!exists(from)) // it may still have to be downloaded, and then it comes to DISTDIR
            for (auto& d : ctx.ro_distdirs)
                if (exists(d + "/" + f.name)) {
                    from = d + "/" + f.name;
                    break;
                }
        if (symlink(from.c_str(), (dir + "/distdir/" + f.name).c_str())) fail_errno("cannot link " + f.name);
    }
}
void Job::clean() {
    InRam::leave(dir);
    in_ram = false;
    remove_tree(dir);
    rmdir(dir_name(dir).c_str());
}
void Job::use_environment(const std::string& bz2) {
    Spawn s;
    s.argv = {"bzip2", "-dc", bz2};
    auto r = capture(s);
    if (r.status) fail("cannot read " + bz2);
    write_file(temp + "/environment", r.out, 0644);
}

static const StrSet& private_vars() { // settings for the package manager, of no use to an ebuild
    static const StrSet s{
        "ACCEPT_CHOSTS", "ACCEPT_KEYWORDS", "ACCEPT_LICENSE", "ACCEPT_PROPERTIES", "ACCEPT_RESTRICT", "AUTOCLEAN", "BINPKG_COMPRESS",
        "BINPKG_COMPRESS_FLAGS", "CLEAN_DELAY", "COLLISION_IGNORE", "CONFIG_PROTECT", "CONFIG_PROTECT_MASK", "DISTDIR",
        "EMERGE_DEFAULT_OPTS", "EMERGE_WARNING_DELAY", "GENTOO_MIRRORS", "INFOPATH", "MANPATH", "INFODIR", "PATH", "ROOTPATH",
        "PKGDIR", "RPMDIR", "PORTAGE_TMPDIR", "PORTAGE_BINHOST", "PORTAGE_TRUST_HELPER", "PORTAGE_XATTR_EXCLUDE", "UNINSTALL_IGNORE",
        "USE", "USE_EXPAND", "USE_EXPAND_HIDDEN", "USE_ORDER", "SYNC", "PORTAGE_LOGDIR", "PORTAGE_LOGDIR_CLEAN",
        "PORTAGE_RO_DISTDIRS", "PORTAGE_SYNC_STALE", "PORTAGE_FETCH_RESUME_MIN_SIZE", "PORTAGE_FETCH_CHECKSUM_TRY_MIRRORS",
        "PORTAGE_GPG_SIGNING_COMMAND", "PORTAGE_SSH_OPTS", "PORTAGE_WORKDIR_MODE", "INSTALL_MASK", "PKG_INSTALL_MASK"};
    return s;
}
static bool is_private(sv k) {
    return private_vars().contains(k) || k.starts_with("FETCHCOMMAND") || k.starts_with("RESUMECOMMAND") ||
           k.starts_with("ALM_") || k.starts_with("PORTAGE_ELOG_") || k.starts_with("PORTAGE_RSYNC_");
}
static bool outside_noise(sv k) { // of the caller's shell, not meant for builds
    static const StrSet s{"_", "HOME", "LOGNAME", "USER", "USERNAME", "MAIL", "PWD", "OLDPWD", "SHLVL", "SHELL", "LS_COLORS", "TMPDIR",
                          "TEMP", "TMP", "DISPLAY", "WAYLAND_DISPLAY", "LD_PRELOAD", "LD_LIBRARY_PATH", "PATH", "PS1", "HOSTNAME",
                          "EDITOR", "PAGER", "LC_ALL", "ROOT", "D", "T", "P", "PN", "PV", "PF", "S", "A", "EAPI", "container"};
    return s.contains(k) || k.starts_with("BASH_") || k.starts_with("SSH_") || k.starts_with("XDG_") || k.starts_with("SUDO_") ||
           k.starts_with("SANDBOX_") || k.starts_with("__") || k.starts_with("DBUS_");
}
static std::string lowered(sv s) {
    std::string r(s);
    for (char& c : r)
        if (c >= 'A' && c <= 'Z') c += 32;
    return r;
}

// The variables of a phase. `keep` lists the ones that always win over the saved environment.
Vars Job::environment(const std::string& phase, bool first, std::string& keep) const {
    std::lock_guard guard(ctx.config_lock);
    Vars e, fixed;
    auto value = [&](sv k) {
        auto it = vars.find(k);
        return it == vars.end() ? std::string() : it->second;
    };
    StrSet unset;
    each_word(value("ENV_UNSET"), [&](sv w) { unset.emplace(w); });
    if (first) {
        for (char** v = environ; *v; ++v) {
            const char* q = std::strchr(*v, '=');
            if (!q) continue;
            sv k(*v, q - *v);
            if (!outside_noise(k) && !unset.contains(k) && !is_private(k)) e[std::string(k)] = q + 1;
        }
        for (auto& [k, v] : vars)
            if (!is_private(k) && !unset.contains(k)) e[k] = v;
        e["PYTHONDONTWRITEBYTECODE"] = "1";
        e["TWISTED_DISABLE_WRITING_OF_PLUGIN_CACHE"] = "1";
        if (const char* all = getenv("LC_ALL"); all && *all) { // LC_ALL would hide the two that must be C
            for (const char* k : {"LC_ADDRESS", "LC_CTYPE", "LC_IDENTIFICATION", "LC_MEASUREMENT", "LC_MONETARY", "LC_NAME", "LC_NUMERIC",
                                  "LC_PAPER", "LC_TELEPHONE", "LC_TIME"})
                e[k] = all;
        }
        for (const char* k : {"LC_COLLATE", "LC_MESSAGES"}) e[k] = "C.UTF-8";
    }
    if (kind == Source) {
        // USE_EXPAND variables show the enabled flags of this package, in the order they were configured.
        std::set<std::string> on;
        each_word(use, [&](sv w) { on.emplace(w); });
        for (auto& var : cfg.use_expand) {
            std::string pre = lowered(var) + "_", v;
            std::vector<std::string> got;
            for (auto& f : on)
                if (f.starts_with(pre)) got.push_back(f.substr(pre.size()));
            each_word(value(var), [&](sv w) {
                if (auto it = std::find(got.begin(), got.end(), w); it != got.end()) {
                    v += (v.empty() ? "" : " ") + *it;
                    got.erase(it);
                }
            });
            for (auto& g : got) v += (v.empty() ? "" : " ") + g;
            if (first) e[var] = v;
        }
        fixed["USE"] = use;
        std::set<std::string> eff;
        for (auto& f : pkg.flags) eff.emplace(f.name);
        for (auto& f : cfg.implicit_flags()) eff.insert(f);
        fixed["IUSE_EFFECTIVE"] = join({eff.begin(), eff.end()});
        fixed["PORTAGE_RESTRICT"] = join({restrict.begin(), restrict.end()});
        fixed["PORTAGE_PROPERTIES"] = join({properties.begin(), properties.end()});
        fixed["__RP_RESTRICT"] = fixed["PORTAGE_RESTRICT"];
    }
    if (value("CBUILD").empty()) e["CBUILD"] = value("CHOST");
    std::string eapi(pkg.eapi);
    int en = std::atoi(eapi.c_str());
    std::string slash = en >= 7 ? "" : "/";
    name_vars(fixed, std::string(pkg.category()), std::string(pkg.pn()), pkg.ver);
    fixed["EAPI"] = eapi;
    fixed["EBUILD"] = ebuild;
    fixed["EBUILD_PHASE"] = phase == "install_qa" ? "install" : phase;
    bool src = phase == "install_qa" || phase == "unpack" || phase == "prepare" || phase == "configure" || phase == "compile" || phase == "test" || phase == "install";
    fixed["EBUILD_PHASE_FUNC"] = (src ? "src_" : "pkg_") + fixed["EBUILD_PHASE"];
    fixed["PORTAGE_BUILDDIR"] = dir;
    fixed["WORKDIR"] = work;
    fixed["T"] = temp;
    fixed["TMPDIR"] = temp;
    fixed["HOME"] = home;
    fixed["D"] = image + slash;
    fixed["ED"] = image + slash;
    fixed["EPREFIX"] = "";
    fixed["ROOT"] = root + slash;
    fixed["EROOT"] = root + slash;
    fixed["SYSROOT"] = "";
    fixed["ESYSROOT"] = "";
    fixed["BROOT"] = "";
    fixed["DISTDIR"] = dir + "/distdir";
    fixed["PORTAGE_ACTUAL_DISTDIR"] = ctx.distdir();
    fixed["FILESDIR"] = dir + "/files";
    fixed["A"] = a;
    fixed["FEATURES"] = value("FEATURES");
    fixed["PORTAGE_CONFIGROOT"] = "/";
    fixed["PORTAGE_REPO_NAME"] = cfg.repo_name(pkg);
    if (pkg.repo < 0 && kind != Source) fixed["PORTAGE_REPO_NAME"] = trim(read_file(pkg.dir + "repository").value_or(""));
    fixed["MERGE_TYPE"] = kind == Binary ? "binary" : kind == Source ? "source" : "";
    fixed["EMERGE_FROM"] = kind == Binary ? "binary" : "ebuild";
    fixed["REPLACING_VERSIONS"] = replacing;
    fixed["REPLACED_BY_VERSION"] = replaced_by;
    fixed["PORTAGE_BUILD_USER"] = ctx.root && has("userpriv") && ctx.uid ? "portage" : "root";
    fixed["PORTAGE_BUILD_GROUP"] = fixed["PORTAGE_BUILD_USER"];
    fixed["PORTAGE_INST_UID"] = std::to_string(geteuid());
    fixed["PORTAGE_INST_GID"] = std::to_string(getegid());
    fixed["PORTAGE_TMPDIR"] = dir_name(tmp);
    fixed["SHELL"] = "/bin/bash";
    fixed["TERM"] = getenv("TERM") ? getenv("TERM") : "dumb";
    if (en <= 6 && pkg.repo >= 0) {
        fixed["PORTDIR"] = cfg.repos[cfg.main_repo].sys_path;
        fixed["ECLASSDIR"] = fixed["PORTDIR"] + "/eclass";
    }
    // Helpers first, then compiler wrappers, then the system.
    std::string path = ctx.runtime() + "/bin";
    std::set<std::string> have;
    auto add = [&](const std::string& p) {
        if (!p.empty() && have.insert(p).second) path += ":" + p;
    };
    if (src) {
        if (has("ccache")) add(is_dir(cfg.host("/usr/lib/ccache/bin")) ? "/usr/lib/ccache/bin" : "/usr/lib64/ccache/bin");
        if (has("distcc")) add("/usr/lib/distcc/bin");
    }
    for (const char* p : {"/usr/local/sbin", "/usr/local/bin", "/usr/sbin", "/usr/bin", "/sbin", "/bin"}) add(p);
    for (const char* k : {"ROOTPATH", "PATH"}) {
        std::string v = value(k);
        size_t i = 0;
        while (i <= v.size()) {
            size_t c = std::min(v.find(':', i), v.size());
            add(v.substr(i, c - i));
            i = c + 1;
        }
    }
    bool fresh = first || kind != Source;
    if (fresh) fixed["PATH"] = path;
    fixed["SANDBOX_LOG"] = temp + "/sandbox.log";
    fixed["SANDBOX_DEBUG_LOG"] = temp + "/sandbox-debug.log";
    fixed["SANDBOX_DEBUG"] = "0";
    fixed["SANDBOX_VERBOSE"] = "1";
    fixed["SANDBOX_DENY"] = "";
    fixed["SANDBOX_PREDICT"] = home + ":/dev/crypto:/var/cache/man:/var/cache/fontconfig:/proc/self/coredump_filter";
    std::string write = dir;
    if (has("ccache")) write += ":" + value("CCACHE_DIR");
    if (has("distcc")) write += ":" + value("DISTCC_DIR");
    fixed["SANDBOX_WRITE"] = write;
    if (!src) { // some pkg_ phases ask
        fixed["CONFIG_PROTECT"] = value("CONFIG_PROTECT");
        fixed["CONFIG_PROTECT_MASK"] = value("CONFIG_PROTECT_MASK");
    }
    fixed["__RP_DIR"] = ctx.runtime();
    fixed["__RP_SELF"] = ctx.self;
    fixed["__RP_ENV"] = temp + "/environment";
    if (!env_out.empty()) fixed["__RP_ENV_OUT"] = env_out;
    fixed["__RP_JOBS"] = std::to_string(std::max(1u, std::thread::hardware_concurrency()));
    if (isatty(2) && !ctx.quiet) fixed["__RP_COLOR"] = "y";
    if (pkg.repo >= 0) fixed["__RP_ECLASS_DIRS"] = join(origin_.empty() || kind != Source ? cfg.eclass_dirs(pkg.repo) : cfg.exlib_dirs(pkg.repo, ebuild), "\n");
    std::string from = origin_;
    if (kind != Source) from = trim(read_file((kind == Binary ? info + "/" : pkg.dir) + "EXHERES").value_or(""));
    if (auto w = words(from); w.size() == 4) {
        name_vars(fixed, std::string(w[1]), std::string(w[2]), std::string(w[3]));
        fixed["PF"] = pkg.pf();
        fixed["__RP_FORMAT"] = "exheres";
        fixed["__RP_LAYOUT"] = w[0];
        if (kind == Source) {
            auto& repo = cfg.repos[pkg.repo];
            fixed["__RP_REPODIR"] = repo.path;
            std::set<std::string> on, groups;
            each_word(use, [&](sv x) { on.emplace(x); });
            std::string opts;
            each_word(pkg.meta("MYOPTIONS"), [&](sv x) {
                size_t q = x.rfind('=');
                sv o = x.substr(0, q), f = x.substr(q + 1);
                if (size_t c = o.find(':'); c != sv::npos) groups.emplace(o.substr(0, c));
                if (f == "+" || on.contains(std::string(f))) opts += (opts.empty() ? "" : " ") + std::string(o);
            });
            fixed["__RP_OPTIONS"] = opts;
            fixed["__RP_OPTION_GROUPS"] = join({groups.begin(), groups.end()});
            std::string prof;
            std::vector<int> repos = repo.masters;
            repos.push_back(pkg.repo);
            for (int r : repos)
                if (auto t = read_file(cfg.repos[r].path + "/profiles/make.defaults"))
                    each_line(*t, [&](sv l) {
                        if (l.starts_with("MULTIBUILD_")) prof += std::string(l) + "\n";
                    });
            fixed["__RP_PROFILE"] = prof;
        }
    }
    fixed["__RP_BASHRCS"] = join(cfg.bashrcs(pkg), "\n");
    keep.clear();
    for (auto& [k, v] : fixed) {
        e[k] = v;
        static const StrSet lasting{"USE", "IUSE_EFFECTIVE", "SANDBOX_DENY", "SANDBOX_PREDICT", "SANDBOX_WRITE"};
        if (!k.starts_with("__") && !lasting.contains(k) && (k != "PATH" || kind != Source)) keep += (keep.empty() ? "" : " ") + k;
    }
    // Settings a package may change for its later phases stay in the saved environment.
    e["__RP_KEEP"] = keep;
    return e;
}

int Job::run_logged(Spawn s) {
    int fd = open(log.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0664);
    if (fd < 0) fail_errno("cannot open " + log);
    struct Watched { // so that it can be made to wait
        pid_t p;
        explicit Watched(pid_t x) : p(x) { Pace::watch(p); }
        ~Watched() { Pace::forget(p); }
    };
    if (ctx.quiet) {
        s.out = fd;
        pid_t c = spawn(s);
        Watched watched(c);
        int r = wait_for(c);
        close(fd);
        return r;
    }
    int p[2];
    if (pipe2(p, O_CLOEXEC)) fail_errno("pipe");
    s.out = p[1];
    std::atomic<bool> done{false};
    pid_t c = spawn(s);
    Watched watched(c);
    close(p[1]);
    // A daemon left behind by a build may hold the pipe open, so the end of the phase counts, not of the pipe.
    std::jthread reader([&] {
        char buf[65536];
        struct pollfd f = {p[0], POLLIN, 0};
        for (;;) {
            int r = poll(&f, 1, done ? 100 : 500);
            if (r == 0 && done) break;
            if (r <= 0) continue;
            ssize_t n = read(p[0], buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            for (ssize_t w = 0; w < n;) {
                ssize_t m = write(fd, buf + w, n - w);
                if (m <= 0) break;
                w += m;
            }
            for (ssize_t w = 0; w < n;) {
                ssize_t m = write(2, buf + w, n - w);
                if (m <= 0) break;
                w += m;
            }
        }
    });
    int r = wait_for(c);
    done = true;
    reader.join();
    close(p[0]);
    close(fd);
    return r;
}

bool Job::phase(const std::string& name) {
    if (interrupted()) return false;
    Screen::state(name);
    static const StrSet src{"unpack", "prepare", "configure", "compile", "test", "install"};
    bool is_src = src.contains(name);
    bool first = !exists(temp + "/environment");
    std::string keep;
    Vars e = environment(name, first, keep);
    bool drop = ctx.root && ctx.uid && is_src && name != "install" && has("userpriv") && !restrict.contains(sv("userpriv")) &&
                !(name == "test" && properties.contains(sv("test_privileged")));
    Spawn s;
    bool box = is_src && in_path("sandbox") && !getenv("SANDBOX_ACTIVE") && (drop ? has("usersandbox") : has("sandbox"));
    if (box) s.argv = {"sandbox"};
    for (auto* w : {"/bin/bash", "--norc", "--noprofile"}) s.argv.push_back(w);
    s.argv.push_back(ctx.runtime() + "/ebuild.bash");
    s.argv.push_back(name);
    if (!first) { // everything else is in the saved environment
        Vars small;
        StrSet k;
        each_word(keep, [&](sv w) { k.emplace(w); });
        for (auto& [n, v] : e)
            if (k.contains(n) || n.starts_with("__RP_") || n.starts_with("SANDBOX_")) small[n] = v;
        e = std::move(small);
    }
    s.env = &e;
    s.cwd = dir;
    if (drop) {
        s.drop = true, s.uid = ctx.uid, s.gid = ctx.gid, s.groups = ctx.groups;
        // What an earlier phase ran by root left in the shared places has to stay writable.
        for (auto& f : list_all(temp)) {
            struct stat st;
            std::string x = temp + "/" + f;
            if (!lstat(x.c_str(), &st) && st.st_uid != ctx.uid && lchown(x.c_str(), ctx.uid, ctx.gid)) {}
        }
    }
    bool live = properties.contains(sv("live")) && name == "unpack";
    bool net_test = properties.contains(sv("test_network")) && name == "test";
    s.net = is_src && has("network-sandbox") && !live && !net_test && !restrict.contains(sv("network-sandbox"));
    s.ipc = is_src && has("ipc-sandbox");
    s.pid = is_src && has("pid-sandbox");
    if (properties.contains(sv("interactive")) && !ctx.quiet) s.in = 0;
    unlink((temp + "/.die").c_str());
    unlink((temp + "/.phase-done").c_str());
    unlink((temp + "/sandbox.log").c_str());
    int r = run_logged(s);
    bool ok = !r && exists(temp + "/.phase-done") && !exists(temp + "/.die");
    if (interrupted()) {
        append_file(log, " * interrupted\n");
        return false;
    }
    if (!ok && !exists(temp + "/.die")) {
        std::string m = " * ERROR: " + pkg.cpv() + " failed (" + name + " phase): exit status " + std::to_string(r) + "\n";
        append_file(log, m);
        if (!ctx.quiet) std::fputs(m.c_str(), stderr);
    }
    if (auto l = read_file(temp + "/sandbox.log"); l && !l->empty()) {
        std::string m = " * ACCESS DENIED: the " + name + " phase tried to touch files outside its build directory:\n" + *l;
        append_file(log, m);
        append_file(temp + "/logging/" + name, "ERROR sandbox violation in " + name + "\n");
        if (!ctx.quiet) std::fputs(m.c_str(), stderr);
        ok = false;
    }
    return ok;
}

std::vector<Message> Job::messages() const {
    std::vector<Message> r;
    for (const char* p : {"pretend", "setup", "unpack", "prepare", "configure", "compile", "test", "install", "package", "instprep", "preinst", "postinst",
                          "prerm", "postrm", "nofetch", "config", "info", "other"})
        if (auto t = read_file(temp + "/logging/" + p))
            each_line(*t, [&](sv l) {
                size_t s = l.find(' ');
                if (s != sv::npos) r.push_back({std::string(l.substr(0, s)), p, std::string(l.substr(s + 1))});
            });
    return r;
}

bool Job::install() {
    remove_tree(image);
    make_dirs(image);
    if (!phase("install")) return false;
    try {
        finish_image();
    } catch (const std::exception& x) {
        std::string m = " * ERROR: " + pkg.cpv() + ": " + x.what() + "\n";
        append_file(log, m);
        append_file(temp + "/logging/install", "ERROR " + std::string(x.what()) + "\n");
        if (!ctx.quiet) std::fputs(m.c_str(), stderr);
        return false;
    }
    return true;
}
bool Job::build() {
    for (const char* p : {"setup", "unpack", "prepare", "configure", "compile", "test"}) {
        if (!std::strcmp(p, "test") && (!has("test") || restrict.contains(sv("test")))) continue;
        if (!phase(p)) return false;
    }
    if (!install()) return false;
    if (!has("keepwork") && !has("noclean")) remove_tree(work);
    return true;
}

// ---- finishing the image -----------------------------------------------------
// Runs `f` for every item on a few threads and passes the first exception on.
template <class T, class F> static void each_parallel(const std::vector<T>& v, F&& f) {
    std::atomic<size_t> next{0};
    std::exception_ptr err;
    std::mutex m;
    {
        std::vector<std::jthread> t;
        size_t n = std::min<size_t>({v.size(), std::max(1u, std::thread::hardware_concurrency()), 8});
        for (size_t k = 0; k < n; ++k)
            t.emplace_back([&] {
                for (size_t i; (i = next++) < v.size();) try {
                        f(v[i]);
                    } catch (...) {
                        std::lock_guard g(m);
                        if (!err) err = std::current_exception();
                    }
            });
    }
    if (err) std::rethrow_exception(err);
}
static std::vector<std::string> read_list(const std::string& path) { // NUL separated
    std::vector<std::string> r;
    auto t = read_file(path);
    for (size_t i = 0; t && i < t->size();) {
        size_t e = std::min(t->find('\0', i), t->size());
        r.push_back(t->substr(i, e - i));
        i = e + 1;
    }
    return r;
}
static bool inside(const std::string& path, const std::vector<std::string>& dirs) {
    for (auto d : dirs) {
        while (d.ends_with("/")) d.pop_back();
        if (!d.empty() && d[0] != '/') d = "/" + d;
        if (d.empty() || path == d || path.starts_with(d + "/")) return true;
    }
    return false;
}

void Job::finish_image() {
    // Files copied out of the build tree belong to the build user there, not here.
    if (ctx.root && ctx.uid)
        walk_tree(image, [&](const std::string& p, const struct stat& st) {
            if (st.st_uid != ctx.uid && st.st_gid != ctx.gid) return;
            std::string f = image + p;
            if (lchown(f.c_str(), st.st_uid == ctx.uid ? 0 : st.st_uid, st.st_gid == ctx.gid ? 0 : st.st_gid)) fail_errno("chown " + f);
            if (!S_ISLNK(st.st_mode) && (st.st_mode & 06000)) chmod(f.c_str(), st.st_mode & 07777);
        });
    for (auto& n : list_all(image + "/usr/share/info"))
        if (n == "dir" || n.starts_with("dir.")) unlink((image + "/usr/share/info/" + n).c_str());
    if (has("fixlafiles")) fix_la_files();
    // The checks see the image before anything is compressed or stripped, as the scripts expect.
    if (!phase("install_qa")) fail("the checks of the installed image failed");
    if (std::atoi(std::string(pkg.eapi).c_str()) >= 8 || has("strict-keepdir")) { // empty directories stay only with keepdir
        std::vector<std::string> dirs;
        walk_tree(image, [&](const std::string& p, const struct stat& st) {
            if (S_ISDIR(st.st_mode)) dirs.push_back(p);
        });
        std::sort(dirs.begin(), dirs.end());
        for (; !dirs.empty(); dirs.pop_back()) rmdir((image + dirs.back()).c_str()); // fails unless empty
    }
    std::set<std::pair<dev_t, ino_t>> seen;
    walk_tree(image, [&](const std::string&, const struct stat& st) { // as built, before anything gets smaller
        if (S_ISREG(st.st_mode) && seen.insert({st.st_dev, st.st_ino}).second) size_ += st.st_size;
    });
    if (!cfg.get("PORTAGE_COMPRESS", "bzip2").empty()) compress_docs();
    scan_and_strip();
    write_info();
}

void Job::fix_la_files() {
    walk_tree(image, [&](const std::string& p, const struct stat& st) {
        if (!S_ISREG(st.st_mode) || !p.ends_with(".la")) return;
        auto t = read_file(image + p);
        if (!t || t->find("libtool") == std::string::npos) return;
        size_t at = t->find("\ndependency_libs='");
        if (at == std::string::npos) return;
        at += 18;
        size_t end = t->find('\'', at);
        if (end == std::string::npos) return;
        size_t ih = t->find("\ninherited_linker_flags='");
        std::vector<std::string> run, dirs, libs, flags;
        auto add = [](std::vector<std::string>& v, std::string x) {
            if (std::find(v.begin(), v.end(), x) == v.end()) v.push_back(std::move(x));
        };
        bool odd = false;
        each_word(sv(*t).substr(at, end - at), [&](sv w) {
            std::string x(w), b = base_name(x);
            if (x.starts_with("-l")) add(libs, x);
            else if (x.ends_with(".la")) {
                if (x[0] == '/' && b.starts_with("lib")) add(libs, "-l" + b.substr(3, b.size() - 6)), add(dirs, "-L" + dir_name(x));
                else add(libs, x);
            } else if (x.starts_with("-L")) add(dirs, x);
            else if (x.starts_with("-R")) add(run, x);
            else if (x.starts_with("-")) add(ih == std::string::npos ? libs : flags, x);
            else odd = true;
        });
        if (odd) return;
        std::string now;
        for (auto* v : {&run, &dirs, &libs})
            for (auto& x : *v) now += " " + x;
        std::string was = t->substr(at, end - at);
        bool change = now != was;
        t->replace(at, was.size(), now);
        if (!flags.empty() && (ih = t->find("\ninherited_linker_flags='")) != std::string::npos) {
            ih += 25;
            size_t e = t->find('\'', ih);
            std::string f;
            std::vector<std::string> all;
            each_word(sv(*t).substr(ih, e - ih), [&](sv w) { add(all, std::string(w)); });
            for (auto& x : flags) add(all, x);
            for (auto& x : all) f += " " + x;
            t->replace(ih, e - ih, f);
            change = true;
        }
        if (change) write_file(image + p, *t, st.st_mode & 07777);
    });
}

void Job::compress_docs() {
    auto want = read_list(temp + "/.PORTAGE_DOCOMPRESS"), skip = read_list(temp + "/.PORTAGE_DOCOMPRESS_SKIP");
    std::string tool = cfg.get("PORTAGE_COMPRESS", "bzip2"), base = base_name(tool);
    const std::string suffix = base == "gzip" ? ".gz" : base == "xz" ? ".xz" : base == "zstd" ? ".zst" : base == "lz4" ? ".lz4" : ".bz2";
    std::vector<std::string> flags;
    if (vars.contains("PORTAGE_COMPRESS_FLAGS")) each_word(vars["PORTAGE_COMPRESS_FLAGS"], [&](sv w) { flags.emplace_back(w); });
    else if (base == "xz") flags = {"-q", "-T1"};
    else if (base == "zstd") flags = {"-q", "--rm"};
    else if (base == "lz4") flags = {"-m", "--rm"};
    else flags = {"-9"};
    std::vector<std::string> patterns;
    each_word(cfg.get("PORTAGE_COMPRESS_EXCLUDE_SUFFIXES", "css gif htm[l]? jp[e]?g js pdf png"), [&](sv w) { patterns.emplace_back(w); });
    auto excluded = [&](const std::string& f) {
        size_t d = f.rfind('.');
        std::string x = d == std::string::npos ? f : f.substr(d + 1);
        for (auto p : patterns) { // these are small regular expressions; "[l]?" is an optional letter
            std::vector<std::string> forms{""};
            for (size_t i = 0; i < p.size(); ++i) {
                if (p[i] == '[' && p.find("]?", i) != std::string::npos) {
                    size_t e = p.find("]?", i);
                    auto more = forms;
                    for (auto& m : more) m += p.substr(i + 1, e - i - 1);
                    forms.insert(forms.end(), more.begin(), more.end());
                    i = e + 1;
                } else {
                    for (auto& m : forms) m += p[i];
                }
            }
            for (auto& m : forms)
                if (m == x) return true;
        }
        return false;
    };
    std::vector<std::string> files, had;
    size_t limit = std::strtoul(cfg.get("PORTAGE_DOCOMPRESS_SIZE_LIMIT", "128").c_str(), nullptr, 10);
    static const char* const packed[] = {".Z", ".gz", ".bz2", ".lzma", ".lz", ".lzo", ".lz4", ".xz", ".zst"};
    walk_tree(image, [&](const std::string& p, const struct stat& st) {
        if (!S_ISREG(st.st_mode) || !st.st_size || !inside(p, want) || inside(p, skip) || p.find('\n') != std::string::npos) return;
        if (limit && size_t(st.st_size) <= limit) return;
        std::string f = image + p;
        for (auto* z : packed)
            if (p.ends_with(z)) {
                std::string plain = f.substr(0, f.size() - std::strlen(z));
                if (exists(plain)) return; // both variants are there: leave them alone
                had.push_back(p);
                bool gz = !std::strcmp(z, ".gz") || !std::strcmp(z, ".Z"), bz = !std::strcmp(z, ".bz2");
                bool x = !std::strcmp(z, ".xz") || !std::strcmp(z, ".lzma");
                if (!gz && !bz && !x) return;
                if (run({gz ? "gunzip" : bz ? "bunzip2" : "unxz", "-f", f})) fail("cannot unpack " + p);
                f = plain;
                break;
            }
        if (!excluded(f)) files.push_back(f);
    });
    if (!had.empty()) {
        std::string m;
        for (auto& p : had) m += "QA   " + p + "\n";
        append_file(temp + "/logging/install", "QA Compressed files in directories that are compressed anyway:\n" + m);
    }
    // Hard links would keep the plain copy alive.
    for (auto& f : files) {
        struct stat st;
        if (lstat(f.c_str(), &st) || st.st_nlink < 2) continue;
        clone_file(f, f + ".alm-copy", st);
        if (rename((f + ".alm-copy").c_str(), f.c_str())) fail_errno("rename " + f);
    }
    std::vector<std::vector<std::string>> batches;
    for (size_t i = 0; i < files.size(); i += 64) {
        std::vector<std::string> c{tool};
        c.insert(c.end(), flags.begin(), flags.end());
        for (size_t k = i; k < std::min(i + 64, files.size()); ++k) {
            unlink((files[k] + suffix).c_str());
            c.push_back(files[k]);
        }
        batches.push_back(std::move(c));
    }
    each_parallel(batches, [](const std::vector<std::string>& c) {
        if (run(c)) fail(c[0] + " failed while compressing documentation");
    });
    // Links whose target got a new name follow it.
    for (bool again = true; again;) {
        again = false;
        walk_tree(image, [&](const std::string& p, const struct stat& st) {
            if (!S_ISLNK(st.st_mode)) return;
            std::string f = image + p, t = link_target(f);
            std::string to = t[0] == '/' ? image + t : dir_name(f) + "/" + t;
            struct stat x;
            if (!stat((t[0] == '/' ? to : f).c_str(), &x) || lstat((to + suffix).c_str(), &x)) return;
            if (S_ISLNK(x.st_mode) && stat((to + suffix).c_str(), &x)) return;
            if (!S_ISREG(x.st_mode)) return;
            unlink(f.c_str());
            unlink((f + suffix).c_str());
            if (symlink((t + suffix).c_str(), (f + suffix).c_str())) fail_errno("cannot link " + p);
            again = true;
        });
    }
}

void Job::scan_and_strip() {
    struct Found {
        std::string path;
        struct stat st;
        Elf elf;
    };
    std::vector<Found> elves;
    std::vector<std::string> archives;
    walk_tree(image, [&](const std::string& p, const struct stat& st) {
        if (!S_ISREG(st.st_mode)) return;
        if (p.ends_with(".a")) archives.push_back(p);
        else if (auto e = read_elf(image + p)) elves.push_back({p, st, std::move(*e)});
    });
    std::map<std::string, std::set<std::string>> gives, wants;
    std::vector<std::string> prestripped, textrel, stack, wx;
    for (auto& f : elves) {
        if (f.elf.dynamic || (f.elf.type >= 1 && f.elf.type <= 3)) { // object files (crt1.o) are listed, too
            std::string needed = join(f.elf.needed, ","), so = f.elf.soname, cat = f.elf.category();
            // A shared object without a soname is known by its file name; an executable is not.
            if (so.empty() && f.elf.type == 3 && f.elf.dynamic && !f.elf.pie) so = base_name(f.path);
            has_elf_ = true;
            needed_lines_ += f.path + " " + needed + "\n";
            elf_lines_ += f.elf.arch() + ";" + f.path + ";" + so + ";" + f.elf.rpath + ";" + needed + ";" + cat + "\n";
            if (!cat.empty()) {
                if (!so.empty()) gives[cat].insert(so);
                for (auto& n : f.elf.needed) wants[cat].insert(n);
            }
            if (f.elf.textrel) textrel.push_back(f.path);
        }
        if (f.elf.type != 1 && f.elf.execstack) stack.push_back(f.path);
        if (f.elf.wx) wx.push_back(f.path);
        if (f.elf.type != 1 && !f.elf.symtab) prestripped.push_back(f.path);
    }
    for (auto& [cat, s] : wants) // what it gives itself is not required from others
        for (auto& so : gives[cat]) s.erase(so);
    auto line = [](const std::map<std::string, std::set<std::string>>& m) {
        std::string r;
        for (auto& [cat, s] : m)
            if (!s.empty()) r += (r.empty() ? "" : " ") + cat + ": " + join({s.begin(), s.end()});
        return r;
    };
    provides_ = line(gives), requires_ = line(wants);

    auto known = [&](const char* var, std::vector<std::string>& v) {
        for (std::string name : {std::string(var), std::string("QA_PREBUILT")}) {
            auto t = read_file(temp + "/." + name);
            if (!t) continue;
            each_word(*t, [&](sv w) {
                std::string g = (w[0] == '/' ? "" : "/") + std::string(w);
                for (size_t i = 0; (i = g.find(".*", i)) != std::string::npos;) g.erase(i, 1); // some are regular expressions
                std::erase_if(v, [&](auto& p) { return !fnmatch(g.c_str(), p.c_str(), 0); });
            });
        }
    };
    if (!restrict.contains(sv("binchecks"))) {
        auto report = [&](const char* title, const std::vector<std::string>& v) {
            if (v.empty()) return;
            std::string m = std::string("QA QA Notice: ") + title + "\n";
            for (auto& p : v) m += "QA   " + p + "\n";
            append_file(temp + "/logging/install", m);
        };
        known("QA_PRESTRIPPED", prestripped), known("QA_TEXTRELS", textrel), known("QA_EXECSTACK", stack);
        report("files that were stripped before the package manager could:", prestripped);
        report("files with text relocations:", textrel);
        report("files with an executable stack:", stack);
        report("files with segments both writable and executable:", wx);
    }

    if (has("nostrip") || restrict.contains(sv("strip"))) return;
    auto want = read_list(temp + "/.PORTAGE_DOSTRIP"), skip = read_list(temp + "/.PORTAGE_DOSTRIP_SKIP");
    std::string chost = vars.contains("CHOST") ? vars["CHOST"] : "";
    auto tool = [&](const char* n) { return in_path(chost + "-" + n) ? chost + "-" + n : std::string(n); };
    std::string strip = tool("strip"), ranlib = tool("ranlib"), objcopy = tool("objcopy");
    Spawn v;
    v.argv = {strip, "--version"};
    bool gnu = capture(v).out.find("GNU") != std::string::npos;
    std::vector<std::string> safe, full;
    if (gnu) safe = {"--strip-unneeded", "-N", "__gentoo_check_ldflags__"};
    full = safe;
    if (gnu) for (const char* x : {"-R", ".comment", "-R", ".GCC.command.line", "-R", ".note.gnu.gold-version"}) full.push_back(x);
    if (vars.contains("PORTAGE_STRIP_FLAGS")) {
        full.clear();
        each_word(vars["PORTAGE_STRIP_FLAGS"], [&](sv w) { full.emplace_back(w); });
    }
    bool split = has("splitdebug") && !restrict.contains(sv("splitdebug"));
    struct Work {
        std::vector<Found*> names; // hard links to one file
        std::string archive;
    };
    std::map<std::pair<dev_t, ino_t>, std::vector<Found*>> inodes;
    for (auto& f : elves)
        if (inside(f.path, want) && !inside(f.path, skip) && !f.path.starts_with("/usr/lib/debug/") && f.elf.symtab) inodes[{f.st.st_dev, f.st.st_ino}].push_back(&f);
    std::vector<Work> todo;
    for (auto& [k, n] : inodes) todo.push_back({n, {}});
    for (auto& p : archives)
        if (inside(p, want) && !inside(p, skip)) todo.push_back({{}, p});
    if (!todo.empty()) append_file(log, "strip: " + strip + " " + join(full) + "\n");
    each_parallel(todo, [&](const Work& w) {
        int out = open("/dev/null", O_WRONLY | O_CLOEXEC);
        struct Close {
            int fd;
            ~Close() { close(fd); }
        } closer{out};
        auto quiet = [&](std::vector<std::string> c) {
            Spawn s;
            s.argv = std::move(c);
            s.out = out;
            return run(s);
        };
        if (!w.archive.empty()) {
            std::string f = image + w.archive;
            struct stat st;
            if (split || lstat(f.c_str(), &st)) return;
            chmod(f.c_str(), st.st_mode | 0200);
            if (!quiet({strip, "-g", f})) quiet({ranlib, f});
            chmod(f.c_str(), st.st_mode & 07777);
            return;
        }
        Found& f = *w.names[0];
        std::string path = image + f.path, tmp = path + ".alm-strip";
        bool object = f.elf.type == 1;
        if (split && (!object || f.path.ends_with(".ko"))) {
            std::string dbg = image + "/usr/lib/debug" + f.path + ".debug";
            make_dirs(dir_name(dbg));
            std::vector<std::string> c{objcopy, "--only-keep-debug"};
            if (has("compressdebug")) c.push_back("--compress-debug-sections");
            c.push_back(path), c.push_back(dbg);
            if (!quiet(c)) {
                chmod(dbg.c_str(), 0644);
                chmod(path.c_str(), f.st.st_mode | 0200);
                quiet({objcopy, "--add-gnu-debuglink=" + dbg, path});
            }
        }
        // strip writes a new file; put the result back into the old one, so that hard links, owner and
        // extended attributes stay as they are.
        std::vector<std::string> c{strip};
        c.insert(c.end(), (object ? safe : full).begin(), (object ? safe : full).end());
        c.push_back("-o"), c.push_back(tmp), c.push_back(path);
        if (quiet(c) || !exists(tmp)) {
            unlink(tmp.c_str());
            append_file(log, " * could not strip " + f.path + "\n");
            return;
        }
        struct stat st = f.st;
        chmod(tmp.c_str(), f.st.st_mode & 07777);
        if (ctx.root && lchown(tmp.c_str(), f.st.st_uid, f.st.st_gid)) {}
        chmod(tmp.c_str(), f.st.st_mode & 07777);
        copy_xattrs(path, tmp);
        struct timespec t[2] = {st.st_atim, st.st_mtim};
        utimensat(AT_FDCWD, tmp.c_str(), t, 0);
        if (rename(tmp.c_str(), path.c_str())) fail_errno("rename " + tmp);
        for (size_t i = 1; i < w.names.size(); ++i) {
            std::string other = image + w.names[i]->path;
            unlink(other.c_str());
            if (link(path.c_str(), other.c_str())) fail_errno("cannot link " + other);
        }
    });
}

void Job::write_info() {
    std::lock_guard guard(ctx.config_lock);
    std::shared_lock<std::shared_mutex> reading;
    if (installed) reading = std::shared_lock(installed->lock);
    std::shared_lock<std::shared_mutex> too;
    if (tools && tools != installed) too = std::shared_lock(tools->lock);
    auto put = [&](const std::string& name, const std::string& v) {
        std::string f = info + "/" + name;
        if (v.empty()) unlink(f.c_str());
        else write_file(f, v + "\n", 0644);
    };
    put("CATEGORY", std::string(pkg.category()));
    put("PF", pkg.pf());
    put("CHOST", vars.contains("CHOST") ? vars["CHOST"] : "");
    put("BUILD_TIME", std::to_string(std::time(nullptr)));
    put("repository", std::string(cfg.repo_name(pkg)));
    put("PKGUSE", join(cfg.package_use(pkg)));
    write_file(info + "/IUSE", squeeze(pkg.iuse) + "\n", 0644);
    if (!exists(info + "/DEFINED_PHASES")) put("DEFINED_PHASES", "-");
    std::set<std::string> eff;
    for (auto& f : pkg.flags) eff.emplace(f.name);
    for (auto& f : cfg.implicit_flags()) eff.insert(f);
    put("IUSE_EFFECTIVE", join({eff.begin(), eff.end()}));
    for (const char* k : {"LICENSE", "PROPERTIES", "RESTRICT"}) put(k, reduced(pkg.meta(k), false, nullptr));
    static const char* const names[] = {"DEPEND", "BDEPEND", "RDEPEND", "IDEPEND", "PDEPEND"};
    for (int c = 0; c < DEP_CLASSES; ++c) {
        std::string d = reduced(pkg.dep_text[c], true, tools && c != RDEPEND && c != PDEPEND ? tools : installed);
        if (c == RDEPEND && has_elf_ && installed)
            // Binaries need at least the C library they were linked against.
            for (const char* libc : {"sys-libs/glibc", "sys-libs/musl"})
                for (Pkg* l : installed->versions(libc))
                    if (l->cp != pkg.cp) {
                        d += (d.empty() ? "" : " ") + (">=" + l->cpv());
                        break;
                    }
        put(names[c], d);
    }
    put("NEEDED", needed_lines_.empty() ? "" : needed_lines_.substr(0, needed_lines_.size() - 1));
    put("NEEDED.ELF.2", elf_lines_.empty() ? "" : elf_lines_.substr(0, elf_lines_.size() - 1));
    put("PROVIDES", provides_);
    put("REQUIRES", requires_);
    if (has("nostrip") || restrict.contains(sv("strip"))) write_file(info + "/DEBUGBUILD", "", 0644);
    if (!origin_.empty()) { // Portage has to find what it looks for in a package's record
        put("EXHERES", origin_);
        for (const char* k : {"DESCRIPTION", "KEYWORDS", "HOMEPAGE"}) put(k, std::string(pkg.meta(k)));
        put("SLOT", std::string(pkg.slot) + (pkg.subslot == pkg.slot ? "" : "/" + std::string(pkg.subslot)));
    }
    if (auto t = read_file(ebuild)) write_file(info + "/" + pkg.pf() + ".ebuild", (origin_.empty() ? "" : "EAPI=8\n") + *t, 0644);
    if (run({"bzip2", "-9f", info + "/environment"})) fail("cannot pack the environment");
    put("SIZE", std::to_string(size_));
}

// ---- SRC_URI -----------------------------------------------------------------
std::vector<SourceFile> source_files(const Job& j, sv text, bool all_flags) {
    // "->" makes this grammar a little different from the others, so it is walked by words.
    auto w = words(text);
    std::vector<SourceFile> out;
    int skip = 0, depth = 0; // skip: depth at which a disabled group began
    int en = std::atoi(std::string(j.pkg.eapi).c_str());
    for (size_t i = 0; i < w.size(); ++i) {
        if (w[i].ends_with("?")) {
            sv f = w[i].substr(0, w[i].size() - 1);
            bool neg = f.starts_with("!");
            if (neg) f.remove_prefix(1);
            bool on = all_flags || flag_on(j.cfg, j.pkg, f) != neg;
            ++i; // the parenthesis
            ++depth;
            if (!on && !skip) skip = depth;
        } else if (w[i] == "(") {
            ++depth;
        } else if (w[i] == ")") {
            if (skip == depth) skip = 0;
            --depth;
        } else if (w[i] != "||") {
            std::string url(w[i]), name = base_name(url);
            if (i + 2 < w.size() + 0 && w[i + 1] == "->") name = w[i + 2], i += 2;
            if (skip) continue;
            bool fetch = !j.restrict.contains(sv("fetch")), mirror = fetch && !j.restrict.contains(sv("mirror"));
            if (en >= 8 && url.starts_with("fetch+")) url = url.substr(6), fetch = true;
            else if (en >= 8 && url.starts_with("mirror+")) url = url.substr(7), fetch = mirror = true;
            auto it = std::find_if(out.begin(), out.end(), [&](auto& s) { return s.name == name; });
            if (it == out.end()) {
                out.push_back({name, {}, fetch, mirror});
                it = out.end() - 1;
            } else {
                it->fetch_ok = it->fetch_ok || fetch, it->mirror_ok = it->mirror_ok || mirror;
            }
            if (url.find("://") != std::string::npos) it->urls.push_back(url);
        }
    }
    return out;
}
} // namespace rp
