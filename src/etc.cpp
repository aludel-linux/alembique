#include "etc.hpp"
#include "sys.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <grp.h>
#include <pwd.h>
#include <set>
#include <sys/mman.h>
#include <unistd.h>

namespace rp {
namespace {
constexpr off_t biggest = 1 << 20; // a file above that is data and no setting
const char* const git_env[][2] = {{"GIT_CONFIG_NOSYSTEM", "1"}, {"GIT_CONFIG_GLOBAL", "/dev/null"}, {"GIT_TERMINAL_PROMPT", "0"}, {"LC_ALL", "C"}};

// Made by programs out of other files, or changing by themselves: neither kept nor put back.
bool made(sv p) {
    static const std::set<sv> names{"/etc/mtab", "/etc/ld.so.cache", "/etc/ld.so.conf", "/etc/resolv.conf", "/etc/adjtime", "/etc/profile.env", "/etc/csh.env", "/etc/machine-id",
                                    "/etc/environment.d/10-gentoo-env.conf", "/etc/udev/hwdb.bin", "/etc/.pwd.lock", "/etc/.updated"};
    static const sv below[] = {"/etc/alembique", "/etc/ssl/certs", "/etc/config-archive"}; // the first one is what the states are
    if (names.contains(p)) return true;
    for (sv b : below)
        if (p == b || (p.starts_with(b) && p[b.size()] == '/')) return true;
    sv n = p.substr(p.rfind('/') + 1);
    if (p.starts_with("/etc/portage/") && (n.starts_with("zz-alm-system") || p.find("/alm-system/") != sv::npos)) return true; // written from the description
    return n == ".git" || n.starts_with("._cfg") || p.find("/.git/") != sv::npos;
}
// Lists of accounts are kept, but never put back as a whole: files on the disk belong to the numbers in them.
bool accounts(sv p) {
    if (p.ends_with('-')) p.remove_suffix(1);
    return p == "/etc/passwd" || p == "/etc/group" || p == "/etc/subuid" || p == "/etc/subgid";
}
// Never kept, even where somebody has left them open to everybody.
bool secret(sv p) {
    if (p.ends_with('-')) p.remove_suffix(1);
    return p == "/etc/shadow" || p == "/etc/gshadow" || p == "/etc/security/opasswd" || (p.starts_with("/etc/ssh/ssh_host_") && p.ends_with("_key")) || p.starts_with("/etc/ssl/private/");
}
// Not for everybody, yet settings and no secrets.
bool rules(sv p) { return p == "/etc/sudoers" || p.starts_with("/etc/sudoers.d/") || p == "/etc/doas.conf"; }

std::string owner_of(uid_t u, gid_t g) {
    static std::map<uid_t, std::string> users;
    static std::map<gid_t, std::string> groups;
    auto& a = users[u];
    auto& b = groups[g];
    if (a.empty()) {
        auto* p = getpwuid(u);
        a = p ? p->pw_name : std::to_string(u);
    }
    if (b.empty()) {
        auto* p = getgrgid(g);
        b = p ? p->gr_name : std::to_string(g);
    }
    return a + ":" + b;
}
bool ids_of(const std::string& owner, uid_t& u, gid_t& g) {
    size_t at = owner.find(':');
    if (at == std::string::npos) return false;
    auto id = [](const std::string& s, auto* found, auto member, auto& to) {
        if (found) return to = found->*member, true;
        auto [end, e] = std::from_chars(s.data(), s.data() + s.size(), to);
        return e == std::errc() && end == s.data() + s.size();
    };
    std::string a = owner.substr(0, at), b = owner.substr(at + 1);
    return id(a, getpwnam(a.c_str()), &passwd::pw_uid, u) && id(b, getgrnam(b.c_str()), &group::gr_gid, g);
}

class Memory { // a file without a place on the disk, as input for git
public:
    Memory() : fd(memfd_create("alm-etc", MFD_CLOEXEC)) {
        if (fd < 0) fail_errno("memfd_create");
    }
    ~Memory() { close(fd); }
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;
    void fill(sv s) {
        while (!s.empty()) {
            ssize_t n = write(fd, s.data(), s.size());
            if (n < 0) {
                if (errno == EINTR) continue;
                fail_errno("cannot hand /etc to git");
            }
            s.remove_prefix(size_t(n));
        }
        if (lseek(fd, 0, SEEK_SET)) fail_errno("lseek");
    }
    const int fd;
};

std::string quoted(const std::string& p) {
    std::string r = "\"";
    for (char c : p) {
        if (c == '"' || c == '\\') r += '\\';
        if (c == '\n') r += "\\n";
        else r += c;
    }
    return r + '"';
}
// Git knows nothing but "may be run"; the rest is a list beside the files.
std::string list_of(const Etc::Tree& t) {
    std::string s;
    char b[16];
    for (auto& [p, f] : t.files) {
        if (f.link || (f.owner == "root:root" && (f.mode == 0644 || f.mode == 0755))) continue;
        std::snprintf(b, sizeof b, "%04o ", unsigned(f.mode));
        s += b + f.owner + " " + quoted(p) + "\n";
    }
    for (auto& [p, x] : t.closed) s += "closed " + x + " " + quoted(p) + "\n";
    return s;
}
std::string unquoted(sv s) {
    std::string r;
    for (size_t i = 1; i + 1 < s.size(); ++i) {
        if (s[i] == '\\' && i + 2 < s.size()) r += s[++i] == 'n' ? '\n' : s[i];
        else r += s[i];
    }
    return r;
}
Spawn git_call(const std::string& store, std::vector<std::string> args, Env& env) {
    for (char** e = environ; *e; ++e) {
        sv x = *e;
        if (size_t at = x.find('='); at != sv::npos && !x.starts_with("GIT_")) env[std::string(x.substr(0, at))] = x.substr(at + 1);
    }
    for (auto& [k, v] : git_env) env[k] = v;
    Spawn s;
    s.argv = {"git", "--git-dir=" + store};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    s.env = &env;
    return s;
}
std::string must(Spawn s) {
    auto r = capture(std::move(s));
    if (r.status) fail("git ended with " + std::to_string(r.status));
    return r.out;
}
} // namespace

Etc::Etc(std::string root) : root_(std::move(root)), store_(root_ + "/var/lib/alembique/etc.git") {}

Etc::Tree Etc::now() const {
    Tree t;
    std::function<void(const std::string&)> go = [&](const std::string& dir) {
        for (auto& n : list_all(root_ + dir)) {
            std::string p = dir + "/" + n;
            struct stat st;
            if (made(p) || lstat((root_ + p).c_str(), &st)) continue;
            if (S_ISDIR(st.st_mode)) {
                go(p);
                continue;
            }
            File f;
            if (S_ISLNK(st.st_mode)) f.text = link_target(root_ + p), f.link = true, f.mode = 0777;
            else if (!S_ISREG(st.st_mode)) continue;
            else if (secret(p) || (!(st.st_mode & 04) && !rules(p)) || st.st_size > biggest) {
                t.closed[p] = std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec) + "/" + std::to_string(st.st_size);
                continue;
            } else {
                auto x = read_file(root_ + p);
                if (!x) continue;
                f.text = std::move(*x), f.mode = st.st_mode & 07777, f.owner = owner_of(st.st_uid, st.st_gid);
            }
            t.files[p] = std::move(f);
        }
    };
    go("/etc");
    return t;
}

std::optional<Etc::Tree> Etc::then(int state) const {
    std::string ref = "refs/tags/state-" + std::to_string(state);
    if (!is_dir(store_)) return {};
    Env env;
    auto all = must(git_call(store_, {"for-each-ref", "--format=%(refname)", ref}, env));
    if (trim(all) != ref) return {};
    return read(ref);
}

std::optional<Etc::Tree> Etc::entry(const std::string& id) const {
    if (!is_dir(store_) || id.size() < 6 || id.find_first_not_of("0123456789abcdef") != std::string::npos) return {};
    Env env;
    auto s = git_call(store_, {"rev-parse", "--quiet", "--verify", id + "^{commit}"}, env);
    if (capture(std::move(s)).status) return {};
    return read(id);
}

std::optional<Etc::Tree> Etc::read(const std::string& ref) const {
    Env env;
    struct Name {
        std::string mode, id, path;
    };
    std::vector<Name> names;
    std::string ask, tree = must(git_call(store_, {"ls-tree", "-r", "-z", "--full-tree", ref}, env));
    for (size_t i = 0, e; i < tree.size() && (e = tree.find('\0', i)) != std::string::npos; i = e + 1) {
        sv l = sv(tree).substr(i, e - i);
        size_t tab = l.find('\t');
        auto w = words(l.substr(0, tab));
        if (tab == sv::npos || w.size() != 3) fail("git ls-tree said something unexpected");
        names.push_back({std::string(w[0]), std::string(w[2]), "/" + std::string(l.substr(tab + 1))});
        ask += names.back().id + "\n";
    }
    Memory in;
    in.fill(ask);
    auto s = git_call(store_, {"cat-file", "--batch"}, env);
    s.in = in.fd;
    std::string out = must(std::move(s)), list;
    Tree t;
    size_t at = 0;
    for (auto& n : names) {
        size_t end = out.find('\n', at), size = 0;
        auto w = end == std::string::npos ? std::vector<sv>{} : words(sv(out).substr(at, end - at));
        if (w.size() != 3 || w[1] != "blob" || std::from_chars(w[2].data(), w[2].data() + w[2].size(), size).ec != std::errc() || end + 1 + size > out.size())
            fail("the history of /etc cannot be read: " + n.path);
        std::string text = out.substr(end + 1, size);
        at = end + 1 + size + 1;
        if (n.path == "/list") list = std::move(text);
        else t.files[n.path] = {std::move(text), n.mode == "120000" ? "" : "root:root", mode_t(n.mode == "120000" ? 0777 : n.mode == "100755" ? 0755 : 0644), n.mode == "120000"};
    }
    each_line(list, [&](sv l) {
        size_t a = l.find(' '), b = l.find(' ', a + 1);
        if (a == sv::npos || b == sv::npos) return;
        std::string path = unquoted(l.substr(b + 1)), what(l.substr(a + 1, b - a - 1));
        if (l.substr(0, a) == "closed") t.closed[path] = what;
        else if (auto it = t.files.find(path); it != t.files.end()) {
            unsigned m = 0;
            std::from_chars(l.data(), l.data() + a, m, 8);
            it->second.mode = m, it->second.owner = what;
        }
    });
    return t;
}

bool Etc::save(int state, const std::string& why) const {
    if (!in_path("git")) fail("there is no git");
    Env env;
    if (!is_dir(store_)) {
        make_dirs(dir_name(store_));
        make_dirs(store_, 0700);
        chmod(store_.c_str(), 0700);
        must(git_call(store_, {"init", "--quiet", "--bare", "--template=", "--initial-branch=etc"}, env));
    }
    Tree t = now();
    std::string list = list_of(t), s, ref = "refs/tags/state-" + std::to_string(state);
    auto data = [&](const std::string& x) { s += "data " + std::to_string(x.size()) + "\n" + x + "\n"; };
    bool first = capture(git_call(store_, {"rev-parse", "--quiet", "--verify", "refs/heads/etc"}, env)).status != 0;
    s += "commit refs/heads/etc\nmark :1\ncommitter alembique <root@localhost> now\n";
    data("state " + std::to_string(state) + ": " + why + "\n");
    if (!first) s += "from refs/heads/etc^0\n";
    s += "deleteall\n";
    for (auto& [p, f] : t.files) {
        s += std::string("M ") + (f.link ? "120000" : f.mode & 0111 ? "100755" : "100644") + " inline " + quoted(p.substr(1)) + "\n";
        data(f.text);
    }
    s += "M 100644 inline list\n";
    data(list);
    s += "\nreset " + ref + "\nfrom :1\n\ndone\n";
    // The same as the last time is no new entry.
    if (!first) {
        auto last = then(state);
        std::string head(trim(must(git_call(store_, {"rev-parse", "refs/heads/etc"}, env))));
        if (last && last->files == t.files && last->closed == t.closed && trim(must(git_call(store_, {"rev-parse", ref}, env))) == head) return false;
    }
    Memory in;
    in.fill(s);
    auto g = git_call(store_, {"fast-import", "--quiet", "--done", "--force", "--date-format=now"}, env);
    g.in = in.fd;
    must(std::move(g));
    must(git_call(store_, {"gc", "--auto", "--quiet"}, env));
    return true;
}

std::vector<std::string> Etc::log() const {
    std::vector<std::string> r;
    if (!is_dir(store_)) return r;
    Env env;
    auto s = capture(git_call(store_, {"log", "--date=format:%Y-%m-%d %H:%M", "--format=%h  %cd  %s", "refs/heads/etc"}, env));
    if (!s.status) each_line(s.out, [&](sv l) { r.emplace_back(l); });
    return r;
}

std::vector<Etc::Change> Etc::differences(const Tree& now, const Tree& then) {
    std::vector<Change> v;
    auto a = now.files.begin(), b = then.files.begin();
    while (a != now.files.end() || b != then.files.end()) {
        Change c;
        bool left = b == then.files.end() || (a != now.files.end() && a->first <= b->first), right = a == now.files.end() || (b != then.files.end() && b->first <= a->first);
        c.path = left ? a->first : b->first;
        if (left) c.was = a++->second;
        if (right) c.will = b++->second;
        if (c.was == c.will || accounts(c.path) || made(c.path)) continue;
        // Whoever closed or opened a file meanwhile meant it: what cannot be compared is only named.
        if ((!c.was && now.closed.contains(c.path)) || (!c.will && then.closed.contains(c.path))) continue;
        v.push_back(std::move(c));
    }
    return v;
}

std::vector<std::vector<std::string>> Etc::memberships(const Tree& now, const Tree& then, std::vector<std::string>& notes) {
    auto parts = [](sv l) {
        std::vector<std::string> r(1);
        for (char c : l)
            if (c == ':') r.emplace_back();
            else r.back() += c;
        return r;
    };
    auto text = [](const Tree& t, const char* p) {
        auto it = t.files.find(p);
        return it == t.files.end() ? std::string() : it->second.text;
    };
    auto people = [&](const Tree& t) {
        std::set<std::string> r;
        each_line(text(t, "/etc/passwd"), [&](sv l) {
            if (auto f = parts(l); f.size() > 6)
                if (long id = std::atol(f[2].c_str()); id >= 1000 && id < 60000) r.insert(f[0]);
        });
        return r;
    };
    auto members = [&](const Tree& t) {
        std::map<std::string, std::set<std::string>> r;
        each_line(text(t, "/etc/group"), [&](sv l) {
            auto f = parts(l);
            if (f.size() < 4) return;
            auto& g = r[f[0]];
            std::replace(f[3].begin(), f[3].end(), ',', ' ');
            for (sv w : words(f[3])) g.emplace(w);
        });
        return r;
    };
    std::vector<std::vector<std::string>> v;
    auto a = people(now), b = people(then);
    if (b.empty()) return v;
    auto x = members(now), y = members(then);
    for (auto& n : a) {
        if (!b.contains(n)) {
            notes.push_back("the account " + n + " was made since then. It stays, with its files; userdel " + n + " removes it");
            continue;
        }
        for (auto& [g, m] : x)
            if (m.contains(n) && !y[g].contains(n)) v.push_back({"gpasswd", "-d", n, g});
        for (auto& [g, m] : y)
            if (m.contains(n) && x.contains(g) && !x[g].contains(n)) v.push_back({"gpasswd", "-a", n, g});
    }
    for (auto& n : b)
        if (!a.contains(n)) notes.push_back("the account " + n + " is gone since then; it would need a new password, so it is not made again");
    return v;
}

void Etc::show(const std::vector<Change>& v, bool contents) {
    for (auto& c : v) {
        if (c.path.starts_with("/etc/runlevels/") && (!c.was || !c.will)) {
            std::printf("  %s service %s in %s\n", c.will ? "+" : "-", base_name(c.path).c_str(), base_name(dir_name(c.path)).c_str());
            continue;
        }
        std::printf("  %s %s%s\n", !c.will ? "-" : c.was ? "~" : "+", c.path.c_str(), c.will && c.will->link ? (" -> " + c.will->text).c_str() : "");
        if (c.was && c.will && (c.was->mode != c.will->mode || c.was->owner != c.will->owner) && !c.was->link && !c.will->link)
            std::printf("      %04o %s, now %04o %s\n", unsigned(c.will->mode), c.will->owner.c_str(), unsigned(c.was->mode), c.was->owner.c_str());
        if (!contents || (c.was && c.was->link) || (c.will && c.will->link) || rules(c.path)) continue;
        std::string a = c.was ? c.was->text : "", b = c.will ? c.will->text : "";
        if (a.find('\0') != std::string::npos || b.find('\0') != std::string::npos) continue;
        std::vector<sv> x, y;
        each_line(a, [&](sv l) { x.push_back(l); });
        each_line(b, [&](sv l) { y.push_back(l); });
        size_t top = 0, end = 0;
        while (top < x.size() && top < y.size() && x[top] == y[top]) ++top;
        while (end + top < x.size() && end + top < y.size() && x[x.size() - 1 - end] == y[y.size() - 1 - end]) ++end;
        size_t shown = 0, all = x.size() + y.size() - 2 * (top + end);
        for (size_t i = top; i + end < x.size() && shown < 12; ++i, ++shown) std::printf("      - %.*s\n", int(x[i].size()), x[i].data());
        for (size_t i = top; i + end < y.size() && shown < 24; ++i, ++shown) std::printf("      + %.*s\n", int(y[i].size()), y[i].data());
        if (all > shown) std::printf("      ... %zu more lines\n", all - shown);
    }
}

void Etc::put_back(const std::vector<Change>& v) const {
    // What goes makes room first: a file can have taken the place of a directory.
    for (auto& c : v) {
        if (c.will) continue;
        std::string at = root_ + c.path;
        if (unlink(at.c_str()) && errno != ENOENT) fail_errno("cannot remove " + at);
        for (std::string d = dir_name(at); d != root_ + "/etc" && !rmdir(d.c_str()); d = dir_name(d)) {}
    }
    for (auto& c : v) {
        if (!c.will) continue;
        std::string at = root_ + c.path;
        struct stat st;
        bool there = !lstat(at.c_str(), &st);
        if (there && S_ISDIR(st.st_mode)) {
            std::printf(" * %s is a directory now; it stays\n", c.path.c_str());
            continue;
        }
        make_dirs(dir_name(at));
        if (c.will->link) {
            std::string fresh = at + ".alm-new";
            unlink(fresh.c_str());
            if (symlink(c.will->text.c_str(), fresh.c_str()) || rename(fresh.c_str(), at.c_str())) fail_errno("cannot make the link " + at);
            continue;
        }
        if (there && S_ISLNK(st.st_mode) && unlink(at.c_str())) fail_errno("cannot replace " + at);
        write_file(at, c.will->text, c.will->mode & 0777);
        uid_t u;
        gid_t g;
        if (!ids_of(c.will->owner, u, g)) std::printf(" * %s belonged to %s, whom nobody knows here\n", c.path.c_str(), c.will->owner.c_str());
        else if (chown(at.c_str(), u, g) && !geteuid()) fail_errno("cannot give away " + at);
        else chmod(at.c_str(), c.will->mode);
        // A package's proposal that says the same has nothing to propose any more.
        std::string name = base_name(at), dir = dir_name(at);
        for (auto& n : list_all(dir))
            if (n.starts_with("._cfg") && n.size() == 10 + name.size() && n.ends_with("_" + name) && read_file(dir + "/" + n) == c.will->text) unlink((dir + "/" + n).c_str());
    }
}
} // namespace rp
