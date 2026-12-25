// The commands an ebuild calls to put files into its image: dobin, doins, dosym and the rest.
// They are real programs, so that find -exec and xargs can call them, and live in this binary.
#include "commands.hpp"
#include "sys.hpp"

#include <algorithm>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fnmatch.h>
#include <grp.h>
#include <map>
#include <set>
#include <pwd.h>
#include <unistd.h>

namespace rp {
namespace {
std::string env(const char* n, const char* other = "") {
    const char* v = getenv(n);
    return v ? v : other;
}
int eapi() { return std::atoi(env("EAPI", "0").c_str()); }

// A failing helper ends the phase, unless nonfatal is in effect.
int helper_fail(const std::string& name, const std::string& why) {
    std::string pre = " \033[31;01m*\033[0m ";
    if (!isatty(2) && env("__RP_COLOR") != "y") pre = " * ";
    std::fprintf(stderr, "%s%s: %s\n", pre.c_str(), name.c_str(), why.c_str());
    if (env("PORTAGE_NONFATAL") == "1") return 1;
    std::string t = env("T"), phase = env("EBUILD_PHASE", "other");
    if (!t.empty() && is_dir(t + "/logging")) {
        append_file(t + "/logging/" + phase, "ERROR " + name + ": " + why + "\n");
        append_file(t + "/.die", name + ": " + why + "\n");
    }
    std::fprintf(stderr, "%sERROR: %s/%s failed (%s phase): %s failed\n", pre.c_str(), env("CATEGORY").c_str(),
                 env("PF").c_str(), phase.c_str(), name.c_str());
    if (pid_t m = std::atoi(env("EBUILD_MASTER_PID").c_str()); m > 0) kill(m, SIGTERM);
    return 1;
}

struct Problem {
    std::string why;
};
[[noreturn]] void bad(const std::string& why) { throw Problem{why}; }

struct Install { // the options of install(1) that insopts and friends take
    mode_t mode = 0644;
    uid_t uid = -1;
    gid_t gid = -1;
    std::vector<std::string> plain; // something we do not know: leave it all to install(1)
    bool external = false;
};
mode_t change_mode(const std::string& m, mode_t from) {
    if (!m.empty() && m.find_first_not_of("01234567") == std::string::npos) return std::strtol(m.c_str(), nullptr, 8);
    size_t i = 0;
    while (i < m.size()) {
        mode_t who = 0;
        for (; i < m.size() && std::strchr("ugoa", m[i]); ++i)
            who |= m[i] == 'u' ? 04700 : m[i] == 'g' ? 02070 : m[i] == 'o' ? 01007 : 07777;
        if (!who) who = 07777;
        while (i < m.size() && std::strchr("+-=", m[i])) {
            char op = m[i++];
            mode_t bits = 0;
            for (; i < m.size() && std::strchr("rwxXst", m[i]); ++i)
                bits |= m[i] == 'r' ? 0444 : m[i] == 'w' ? 0222 : m[i] == 'x' ? 0111 : m[i] == 's' ? 06000 : m[i] == 't' ? 01000
                        : (S_ISDIR(from) || (from & 0111)) ? 0111 : 0;
            bits &= who;
            if (op == '+') from |= bits;
            else if (op == '-') from &= ~bits;
            else from = (from & ~who) | bits;
        }
        if (i < m.size() && m[i] != ',') bad("bad mode " + m);
        ++i;
    }
    return from & 07777;
}
uid_t user_id(const std::string& u) {
    if (u.find_first_not_of("0123456789") == std::string::npos) return std::atoi(u.c_str());
    if (auto* p = getpwnam(u.c_str())) return p->pw_uid;
    bad("no such user: " + u);
}
gid_t group_id(const std::string& g) {
    if (g.find_first_not_of("0123456789") == std::string::npos) return std::atoi(g.c_str());
    if (auto* p = getgrnam(g.c_str())) return p->gr_gid;
    bad("no such group: " + g);
}
Install options(const std::string& text, mode_t dflt) {
    Install o;
    o.mode = dflt;
    std::vector<std::string> w;
    each_word(text, [&](sv x) { w.emplace_back(x); });
    o.plain = w;
    for (size_t i = 0; i < w.size(); ++i) {
        std::string v;
        auto value = [&](const char* s, const char* l) {
            if (w[i] == s || w[i] == l) {
                if (i + 1 >= w.size()) bad("missing value after " + w[i]);
                v = w[++i];
                return true;
            }
            if (w[i].starts_with(std::string(l) + "=")) return v = w[i].substr(std::strlen(l) + 1), true;
            if (w[i].size() > 2 && w[i].starts_with(s) && w[i][1] != '-') return v = w[i].substr(2), true;
            return false;
        };
        if (value("-m", "--mode")) o.mode = change_mode(v, 0);
        else if (value("-o", "--owner")) o.uid = user_id(v);
        else if (value("-g", "--group")) o.gid = group_id(v);
        else if (w[i] == "-p" || w[i] == "--preserve-timestamps" || w[i] == "-c") continue;
        else o.external = true;
    }
    return o;
}

struct Helper {
    std::string name;
    std::vector<std::string> args;
    std::string ed = env("ED");
    Helper(std::string n, std::vector<std::string> a) : name(std::move(n)), args(std::move(a)) {
        while (ed.ends_with("/")) ed.pop_back();
        if (ed.empty()) bad("called without an image directory (ED)");
    }

    std::string below(const std::string& p) const { return ed + (p.starts_with("/") ? "" : "/") + p; }
    void own(const std::string& p, const Install& o) const {
        if ((o.uid != uid_t(-1) || o.gid != gid_t(-1)) && lchown(p.c_str(), o.uid, o.gid)) bad("cannot change the owner of " + p);
    }
    void make(const std::string& p) const {
        if (!mkdir(p.c_str(), 0755)) return;
        int why = errno; // is_dir() would leave its own
        if (!is_dir(p)) bad("cannot create " + p + ": " + std::strerror(why));
    }
    void directory(const std::string& p) const {
        // These make their directories without looking at diropts.
        static const std::set<std::string> plains{"dobin", "dosbin", "dodoc", "doexe", "doinfo", "dolib", "dolib.a", "dolib.so", "doman", "domo", "dohtml"};
        bool plain = plains.contains(name);
        if (is_dir(p)) return;
        // Only the last one gets the options; what leads there is made as usual.
        std::vector<std::string> above;
        for (std::string d = dir_name(p); !is_dir(d); d = dir_name(d)) above.push_back(d);
        for (; !above.empty(); above.pop_back()) {
            make(above.back());
            chmod(above.back().c_str(), 0755);
        }
        Install o = options(plain ? "-m0755" : env("DIROPTIONS", "-m0755"), 0755);
        if (o.external) {
            std::vector<std::string> c{"install", "-d"};
            c.insert(c.end(), o.plain.begin(), o.plain.end());
            c.push_back(p);
            if (run(c)) bad("cannot create " + p);
            return;
        }
        make(p);
        chmod(p.c_str(), o.mode);
        own(p, o);
    }
    void file(const std::string& from, const std::string& to, const Install& o) const {
        if (o.external) {
            std::vector<std::string> c{"install"};
            c.insert(c.end(), o.plain.begin(), o.plain.end());
            c.push_back(from), c.push_back(to);
            if (run(c)) bad("install failed for " + from);
            return;
        }
        struct stat st;
        if (stat(from.c_str(), &st)) bad(from + ": " + std::strerror(errno));
        if (!S_ISREG(st.st_mode)) bad(from + " is not a regular file");
        st.st_mode = (st.st_mode & S_IFMT) | o.mode;
        st.st_uid = geteuid(), st.st_gid = getegid();
        struct stat dst;
        if (!stat(to.c_str(), &dst) && dst.st_dev == st.st_dev && dst.st_ino == st.st_ino) bad(from + " and " + to + " are the same file");
        clone_file(real_path(from), to, st);
        if (o.uid != uid_t(-1) || o.gid != gid_t(-1)) {
            own(to, o);
            chmod(to.c_str(), o.mode); // chown drops the special bits
        }
    }
    std::vector<std::string> some() const {
        if (args.empty()) bad("at least one argument needed");
        return args;
    }

    // doins and everything built on it; -r keeps directories.
    void doins(const std::string& dir, const Install& o, bool recursive, const std::vector<std::string>& files, bool links = true) const {
        std::string top = below(dir);
        bool any = false;
        std::function<void(const std::string&, const std::string&)> put = [&](const std::string& f, const std::string& to) {
            struct stat st;
            if (lstat(f.c_str(), &st)) bad(f + " does not exist");
            auto source = [&] { // DISTDIR is a directory of links; a file from there is a file
                std::string t = link_target(f);
                return t.starts_with("/") && link_target(env("DISTDIR") + "/" + base_name(t)) == t;
            };
            if (links && S_ISLNK(st.st_mode) && !source()) {
                directory(dir_name(to));
                unlink(to.c_str());
                if (symlink(link_target(f).c_str(), to.c_str())) bad("cannot create the link " + to);
                any = true;
                return;
            }
            if (stat(f.c_str(), &st)) bad(f + " does not exist");
            if (S_ISDIR(st.st_mode)) {
                directory(to);
                any = true;
                for (auto& n : list_all(f)) put(f + "/" + n, to + "/" + n);
                return;
            }
            directory(dir_name(to));
            file(f, to, o);
            any = true;
        };
        for (auto f : files) {
            while (f.size() > 1 && f.ends_with("/")) f.pop_back();
            struct stat st;
            if (!lstat(f.c_str(), &st) && !(links && S_ISLNK(st.st_mode)) && is_dir(f) && !recursive) {
                if (name == "dodoc") bad(f + " is a directory; use -r");
                std::fprintf(stderr, " * %s: %s is a directory, left out (no -r)\n", name.c_str(), f.c_str());
                continue;
            }
            std::string b = base_name(f);
            if (b == "." || b == "..") { // the contents, not the name
                for (auto& n : list_all(f)) put(f + "/" + n, top + "/" + n);
                any = true;
                continue;
            }
            put(f, top + "/" + b);
        }
        if (!any) bad("no files were installed");
    }

    void bin(const std::string& dir) const {
        std::string top = below(env("__E_DESTTREE", "/usr") + dir);
        directory(top);
        Install o = options("-m0755", 0755);
        if (geteuid() == 0) o.uid = 0, o.gid = 0;
        for (auto& f : some()) {
            if (!exists(f)) bad(f + " does not exist");
            file(f, top + "/" + base_name(f), o);
        }
    }
    void lib(const std::string& opts) const {
        std::string abi = env("ABI"), libdir = env(("LIBDIR_" + abi).c_str());
        if (abi.empty() || libdir.empty()) libdir = "lib";
        std::string top = below(env("__E_DESTTREE", "/usr") + "/" + libdir);
        directory(top);
        Install o = options(opts, 0644);
        for (auto& f : some()) {
            std::string to = top + "/" + base_name(f);
            if (!exists(f)) bad(f + " does not exist");
            struct stat st;
            if (!lstat(f.c_str(), &st) && S_ISLNK(st.st_mode)) {
                unlink(to.c_str());
                if (symlink(link_target(f).c_str(), to.c_str())) bad("cannot create the link " + to);
            } else {
                file(f, to, o);
            }
        }
    }
    void man() const {
        std::string i18n;
        for (auto f : some()) {
            if (f.starts_with("-i18n=")) {
                i18n = f.substr(6) + "/"; // "-i18n=" alone says: no language, whatever the name looks like
                continue;
            }
            std::string b = base_name(f), stem = b, lang = i18n;
            for (sv z : {".Z", ".gz", ".bz2", ".xz", ".zst"})
                if (stem.ends_with(z)) stem.resize(stem.size() - z.size());
            size_t dot = stem.rfind('.');
            std::string section = dot == std::string::npos ? "" : stem.substr(dot + 1);
            if (section.empty() || !(std::isdigit(static_cast<unsigned char>(section[0])) || section[0] == 'n'))
                bad(f + " has no man page section");
            std::string to = b;
            // foo.pl.1 is the Polish page foo.1
            if (eapi() >= 2 && (i18n.empty() || eapi() < 4)) {
                size_t d2 = dot ? stem.rfind('.', dot - 1) : std::string::npos;
                if (d2 != std::string::npos) {
                    std::string l = stem.substr(d2 + 1, dot - d2 - 1);
                    auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
                    bool ok = l.size() == 2 && lower(l[0]) && lower(l[1]);
                    if (l.size() == 5) ok = lower(l[0]) && lower(l[1]) && l[2] == '_' && std::isupper(static_cast<unsigned char>(l[3])) &&
                                            std::isupper(static_cast<unsigned char>(l[4]));
                    if (ok) lang = l + "/", to = b.substr(0, d2) + b.substr(dot);
                }
            }
            if (!exists(f)) bad(f + " does not exist");
            std::string dir = below("/usr/share/man/" + lang + "man" + section.substr(0, 1));
            directory(dir);
            file(f, dir + "/" + to, options("-m0644", 0644));
        }
    }
    void sym() const {
        auto a = args;
        bool rel = !a.empty() && a[0] == "-r";
        if (rel) a.erase(a.begin());
        if (rel && eapi() < 8) bad("-r needs EAPI 8");
        if (a.size() != 2) bad("two arguments needed, got " + std::to_string(a.size()));
        std::string target = a[0], name = a[1], to = below(name);
        if (name.ends_with("/") || (is_dir(to) && !link_target(to).size())) bad(name + " needs a file name, not a directory");
        if (rel) {
            if (!target.starts_with("/")) bad("-r needs an absolute target");
            auto parts = [](const std::string& p) {
                std::vector<std::string> v;
                size_t i = 0;
                while (i <= p.size()) {
                    size_t e = std::min(p.find('/', i), p.size());
                    std::string w = p.substr(i, e - i);
                    if (w == ".." && !v.empty()) v.pop_back();
                    else if (!w.empty() && w != "." && w != "..") v.push_back(w);
                    i = e + 1;
                }
                return v;
            };
            auto t = parts(target), d = parts(dir_name("/" + name));
            size_t same = 0;
            while (same < t.size() && same < d.size() && t[same] == d[same]) ++same;
            std::string r;
            for (size_t i = same; i < d.size(); ++i) r += "../";
            for (size_t i = same; i < t.size(); ++i) r += t[i] + (i + 1 < t.size() ? "/" : "");
            while (r.size() > 1 && r.ends_with("/")) r.pop_back();
            target = r.empty() ? "." : r;
        }
        directory(dir_name(to));
        unlink(to.c_str());
        if (symlink(target.c_str(), to.c_str())) bad("cannot create " + name + ": " + std::strerror(errno));
    }
    // fowners and fperms: paths below the image, options passed through.
    void perms(const char* tool) const {
        std::vector<std::string> c{tool};
        bool spec = false;
        for (auto& x : some()) {
            if (x.starts_with("-") && !(name == "fperms" && spec == false && x.find_first_not_of("-rwxXstugoa=+,") == std::string::npos && x != "-R"))
                c.push_back(x);
            else if (!spec) c.push_back(x), spec = true;
            else c.push_back(below(x));
        }
        if (run(c)) bad(std::string(tool) + " failed");
    }
    void keep() const {
        for (auto& a : some()) {
            if (a.starts_with("-")) continue;
            std::string d = below(a);
            directory(d);
            std::string slot = env("SLOT", "0");
            slot = slot.substr(0, slot.find('/'));
            write_file(d + "/.keep_" + env("CATEGORY") + "_" + env("PN") + "-" + slot, "", 0644);
        }
    }
    void mo() const {
        std::string base = eapi() >= 7 ? "/usr" : env("__E_DESTTREE", "/usr"), app = env("MOPREFIX", env("PN").c_str());
        for (auto& f : some()) {
            std::string b = base_name(f), lang = b.substr(0, b.rfind('.'));
            std::string dir = below(base + "/share/locale/" + lang + "/LC_MESSAGES");
            directory(dir);
            file(f, dir + "/" + app + ".mo", options("-m0644", 0644));
        }
    }
};

// newbin SOURCE NAME: the plain helper, with the file under another name first.
int renamed(const std::string& name, std::vector<std::string> args) {
    if (args.size() != 2) bad("two arguments needed, got " + std::to_string(args.size()));
    if (args[1].find('/') != std::string::npos) bad("the new name must not contain a slash: " + args[1]);
    std::string tmp = env("T") + "/.new-" + std::to_string(getpid());
    make_dirs(tmp);
    std::string to = tmp + "/" + args[1];
    if (args[0] == "-") {
        std::string data(1 << 16, 0), all;
        for (ssize_t n; (n = read(0, data.data(), data.size())) > 0;) all.append(data, 0, n);
        write_file(to, all, 0644);
    } else {
        struct stat st;
        if (lstat(args[0].c_str(), &st)) bad(args[0] + " does not exist");
        if (is_dir(args[0])) bad(args[0] + " is a directory");
        if (S_ISLNK(st.st_mode) && name == "newins") {
            if (symlink(link_target(args[0]).c_str(), to.c_str())) bad("cannot link " + to);
        } else {
            stat(args[0].c_str(), &st);
            st.st_uid = geteuid(), st.st_gid = getegid();
            clone_file(real_path(args[0]), to, st);
        }
    }
    int r = helper("do" + name.substr(3), {to});
    remove_tree(tmp);
    return r;
}
} // namespace

const std::vector<std::string>& helper_names() {
    static const std::vector<std::string> all{
        "dobin",  "dosbin",  "doins",  "doexe",  "dodir",   "dodoc",    "doman",   "dosym",      "dohard",    "doheader",
        "doinfo", "doinitd", "doconfd", "doenvd", "dolib",  "dolib.a",  "dolib.so", "domo",      "dohtml",    "fowners",
        "fperms", "keepdir", "newbin", "newsbin", "newins", "newexe",   "newdoc",  "newman",     "newheader", "newinitd",
        "newconfd", "newenvd", "newlib.a", "newlib.so", "emake"};
    return all;
}

int helper(const std::string& name, std::vector<std::string> args) {
    try {
        if (name == "emake") {
            std::vector<std::string> c;
            auto add = [&](const std::string& s) { each_word(s, [&](sv w) { c.emplace_back(w); }); };
            add(env("MAKE", "make"));
            add(env("MAKEOPTS"));
            c.insert(c.end(), args.begin(), args.end());
            add(env("EXTRA_EMAKE"));
            if (env("PORTAGE_QUIET") != "1") std::fprintf(stderr, "%s\n", join(c).c_str());
            Spawn s;
            s.argv = c;
            s.in = 0;
            int r = wait_for(spawn(s));
            if (!r) return 0;
            // A failing emake is often asked about on purpose, so its status is kept.
            if (env("PORTAGE_NONFATAL") == "1") return r;
            helper_fail(name, "exit status " + std::to_string(r));
            return r;
        }
        if (name.starts_with("new")) {
            int r = renamed(name, args);
            return r;
        }
        Helper h(name, args);
        bool rec = !args.empty() && args[0] == "-r";
        auto files = args;
        if (rec) files.erase(files.begin());
        auto need = [&] {
            if (files.empty()) bad("at least one argument needed");
        };
        bool opts = eapi() < 8;
        if (name == "dobin") h.bin("/bin");
        else if (name == "dosbin") h.bin("/sbin");
        else if (name == "doins") {
            need();
            h.doins(env("__E_INSDESTTREE"), options(env("INSOPTIONS", "-m0644"), 0644), rec, files, eapi() >= 4);
        } else if (name == "doexe") {
            need();
            std::string dir = h.below(env("__E_EXEDESTTREE"));
            h.directory(dir);
            Install o = options(env("EXEOPTIONS", "-m0755"), 0755);
            for (auto& f : files) {
                if (!exists(f)) bad(f + " does not exist");
                if (is_dir(f)) bad(f + " is a directory");
                h.file(f, dir + "/" + base_name(f), o);
            }
        } else if (name == "dodir") {
            for (auto& d : h.some()) h.directory(h.below(d));
        } else if (name == "dodoc") {
            need();
            std::string dir = "/usr/share/doc/" + env("PF") + "/" + env("__E_DOCDESTTREE");
            for (auto& f : files)
                if (!exists(f)) bad(f + " does not exist");
            std::erase_if(files, [](auto& f) { // empty files say nothing
                struct stat st;
                return !stat(f.c_str(), &st) && S_ISREG(st.st_mode) && !st.st_size;
            });
            if (files.empty()) return 0;
            h.doins(dir, options("-m0644", 0644), rec, files, eapi() >= 4);
        } else if (name == "doman") h.man();
        else if (name == "dosym") h.sym();
        else if (name == "dohard") {
            if (eapi() >= 4) bad("banned in EAPI " + env("EAPI"));
            if (args.size() != 2 || link(h.below(args[0]).c_str(), h.below(args[1]).c_str())) bad("cannot link");
        } else if (name == "doheader") {
            need();
            h.doins("/usr/include", options(opts ? env("INSOPTIONS", "-m0644") : "-m0644", 0644), rec, files);
        } else if (name == "doinfo") {
            need();
            h.doins("/usr/share/info", options("-m0644", 0644), false, files, false);
        } else if (name == "doinitd") {
            std::string dir = h.below("/etc/init.d");
            h.directory(dir);
            for (auto& f : h.some()) h.file(f, dir + "/" + base_name(f), options(opts ? env("EXEOPTIONS", "-m0755") : "-m0755", 0755));
        } else if (name == "doconfd" || name == "doenvd") {
            need();
            h.doins(name == "doconfd" ? "/etc/conf.d" : "/etc/env.d", options(opts ? env("INSOPTIONS", "-m0644") : "-m0644", 0644), false, files);
        } else if (name == "dolib") {
            if (eapi() >= 7) bad("banned in EAPI " + env("EAPI"));
            h.lib(env("LIBOPTIONS", "-m0644"));
        } else if (name == "dolib.a") h.lib("-m0644");
        else if (name == "dolib.so") h.lib("-m0755");
        else if (name == "domo") {
            if (eapi() >= 9) bad("banned in EAPI " + env("EAPI"));
            h.mo();
        } else if (name == "dohtml") {
            if (eapi() >= 7) bad("banned in EAPI " + env("EAPI"));
            std::erase_if(files, [](auto& f) { return f.starts_with("-"); });
            need();
            h.doins("/usr/share/doc/" + env("PF") + "/html", options("-m0644", 0644), rec, files);
        } else if (name == "fowners") h.perms("chown");
        else if (name == "fperms") h.perms("chmod");
        else if (name == "keepdir") h.keep();
        else bad("unknown helper");
        return 0;
    } catch (const Problem& p) {
        return helper_fail(name, p.why);
    } catch (const std::exception& e) {
        return helper_fail(name, e.what());
    }
}
} // namespace rp
