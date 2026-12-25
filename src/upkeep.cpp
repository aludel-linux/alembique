// What is left to do after an update: reading the news, and accepting new versions of configuration files.
#include "upkeep.hpp"

#include "commands.hpp"
#include "merge.hpp"
#include "resolver.hpp"

#include <algorithm>
#include <cstring>
#include <regex>
#include <set>
#include <termios.h>
#include <unistd.h>

namespace rp {
// ---- news ----------------------------------------------------------------------
namespace {
struct News {
    const Context& ctx;
    const Config& cfg = ctx.cfg;
    std::string dir = cfg.host("/var/lib/gentoo/news");

    std::string list_file(const std::string& repo, const char* kind) const { return dir + "/news-" + repo + "." + kind; }
    std::string lock_file(const std::string& repo) const { return dir + "/.news-" + repo + ".unread.portage_lockfile"; }
    std::set<std::string> list(const std::string& repo, const char* kind) const {
        std::set<std::string> v;
        if (auto t = read_file(list_file(repo, kind))) each_line(*t, [&](sv l) {
            if (l = trim(l); !l.empty() && l[0] != '#') v.emplace(l);
        });
        return v;
    }
    void save(const std::string& repo, const char* kind, const std::set<std::string>& v) const {
        std::string s, f = list_file(repo, kind);
        for (auto& x : v) s += x + "\n";
        write_file(f, s, 0664);
        if (ctx.root && ctx.gid && chown(f.c_str(), 0, ctx.gid)) {}
        chmod(f.c_str(), 0664);
    }
    std::string item_dir(const Repo& r, const std::string& item) const { return r.path + "/metadata/news/" + item; }
    std::string text_file(const Repo& r, const std::string& item) const {
        std::string base = item_dir(r, item) + "/" + item + ".";
        for (std::string l : {getenv("LANG") ? std::string(getenv("LANG")).substr(0, 2) : std::string("en"), std::string("en")})
            if (exists(base + l + ".txt")) return base + l + ".txt";
        return base + "en.txt";
    }
    std::string profile() const {
        for (const char* l : {"/etc/portage/make.profile", "/etc/make.profile"})
            if (std::string p = real_path(cfg.host(l)); !p.empty())
                if (size_t i = p.find("/profiles/"); i != std::string::npos) return p.substr(i + 10);
        return "";
    }
    bool relevant(const std::string& file, const Installed& inst, const std::string& here) const {
        auto t = read_file(file);
        if (!t) return false;
        std::string format;
        std::map<std::string, bool> any; // conditions of one kind are alternatives
        bool good = true;
        each_line(*t, [&](sv l) {
            size_t c = l.find(':');
            if (c == sv::npos) return;
            sv k = l.substr(0, c), v = trim(l.substr(c + 1));
            if (k == "News-Item-Format" && format.empty()) format = v;
            bool hit = false;
            if (k == "Display-If-Installed") {
                auto a = parse_atom(v);
                if (!a) {
                    good = false;
                    return;
                }
                for (Pkg* p : inst.versions(a->cp)) hit = hit || matches(cfg, *p, *a, nullptr, true);
            } else if (k == "Display-If-Profile") {
                hit = v == here || (v.ends_with("/*") && !format.starts_with("1.") && sv(here).starts_with(v.substr(0, v.size() - 1)));
            } else if (k == "Display-If-Keyword") {
                hit = v == cfg.arch;
            } else return;
            any[std::string(k)] |= hit;
        });
        return good && (format.starts_with("1.") || format.starts_with("2.")) && std::all_of(any.begin(), any.end(), [](auto& x) { return x.second; });
    }
};
} // namespace

std::map<std::string, int> check_news(const Context& ctx, const Installed& inst, bool update) {
    News n{ctx};
    std::map<std::string, int> count;
    std::string here = n.profile();
    for (auto& r : ctx.cfg.repos) {
        auto unread = n.list(r.name, "unread"), skip = n.list(r.name, "skip");
        std::string from = r.path + "/metadata/news";
        if (update && ctx.root && is_dir(from)) {
            make_dirs(n.dir);
            Lock lock(n.lock_file(r.name), "the list of news");
            unread = n.list(r.name, "unread"), skip = n.list(r.name, "skip");
            auto u = unread, s = skip;
            for (auto& item : list_dir(from))
                if (!skip.contains(item) && n.relevant(from + "/" + item + "/" + item + ".en.txt", inst, here)) unread.insert(item), skip.insert(item);
            if (u != unread) n.save(r.name, "unread", unread);
            if (s != skip) n.save(r.name, "skip", skip);
        }
        if (is_dir(from) || !unread.empty()) count[r.name] = unread.size();
    }
    return count;
}

void tell_about_news(const Context& ctx, const Installed& inst) {
    int all = 0;
    for (auto& [repo, n] : check_news(ctx, inst)) {
        if (n) std::fprintf(stderr, "%s * %d news items from repository '%s' are unread.\n", all ? "" : "\n", n, repo.c_str());
        all += n;
    }
    if (all) std::fputs(" * Read them with: alm news read\n", stderr);
}

int news_command(const std::vector<std::string>& a) {
    Config cfg("");
    Context ctx(cfg);
    Installed inst(cfg);
    News n{ctx};
    std::string what = a.empty() ? "list" : a[0], which = a.size() > 1 ? a[1] : what == "read" ? "new" : "all";
    if (what != "list" && what != "read" && what != "unread" && what != "count")
        return std::fputs("alm news [list | count | read [new|all|NUMBER...] | unread NUMBER...|all]\n", stderr), 2;
    check_news(ctx, inst);
    struct Item {
        const Repo* repo;
        std::string name;
        bool unread;
    };
    std::vector<Item> items;
    for (auto& r : cfg.repos) {
        auto u = n.list(r.name, "unread");
        for (auto& x : u) items.push_back({&r, x, true});
        for (auto& x : n.list(r.name, "read"))
            if (!u.contains(x)) items.push_back({&r, x, false});
    }
    std::erase_if(items, [&](auto& i) { return !is_dir(n.item_dir(*i.repo, i.name)); });
    std::sort(items.begin(), items.end(), [](auto& x, auto& y) { return x.name != y.name ? x.name < y.name : x.repo < y.repo; });
    if (what == "count") {
        std::printf("%zu\n", which == "all" && a.size() > 1 ? items.size() : size_t(std::count_if(items.begin(), items.end(), [](auto& i) { return i.unread; })));
        return 0;
    }
    std::set<size_t> pick;
    for (size_t i = what == "list" ? 0 : 1; i < std::max<size_t>(a.size(), 2); ++i) {
        std::string w = i < a.size() ? a[i] : which;
        if (what == "list" && i == 0) continue;
        if (w == "all" || w == "new") {
            for (size_t k = 0; k < items.size(); ++k)
                if (w == "all" || items[k].unread) pick.insert(k);
        } else {
            int k = std::atoi(w.c_str());
            if (k < 1 || size_t(k) > items.size()) fail("there is no news item " + w);
            pick.insert(k - 1);
        }
    }
    std::map<const Repo*, std::pair<std::set<std::string>, std::set<std::string>>> change; // now read, now unread
    for (size_t k : pick) {
        auto& i = items[k];
        auto t = read_file(n.text_file(*i.repo, i.name));
        if (what == "unread") {
            change[i.repo].second.insert(i.name);
            continue;
        }
        if (!t) continue;
        if (what == "read") {
            std::printf("%s%s\n%s", k == *pick.begin() ? "" : "\n", i.name.c_str(), t->c_str());
            change[i.repo].first.insert(i.name);
            continue;
        }
        std::string title;
        each_line(*t, [&](sv l) {
            if (title.empty() && l.starts_with("Title:")) title = trim(l.substr(6));
        });
        std::printf("  [%zu]%s %c %s  %s%s\n", k + 1, k < 9 ? " " : "", i.unread ? 'N' : ' ', i.name.substr(0, 10).c_str(), title.c_str(),
                    i.repo == &cfg.repos[cfg.main_repo] ? "" : ("  (" + i.repo->name + ")").c_str());
    }
    if (what == "list" && items.empty()) std::puts("No news.");
    if (what == "read" && pick.empty()) std::puts("No news is good news.");
    for (auto& [r, c] : change) {
        if (!ctx.root) {
            std::fputs("(only root can change which items count as read)\n", stderr);
            break;
        }
        Lock lock(n.lock_file(r->name), "the list of news");
        auto unread = n.list(r->name, "unread"), read = n.list(r->name, "read");
        for (auto& x : c.first) unread.erase(x), read.insert(x);
        for (auto& x : c.second) read.erase(x), unread.insert(x);
        n.save(r->name, "unread", unread);
        n.save(r->name, "read", read);
    }
    return 0;
}

// ---- dispatch-conf -----------------------------------------------------------------
namespace {
struct Conf {
    std::string current, fresh; // /etc/x and /etc/._cfg0000_x
};
std::string quoted(const std::string& s) {
    std::string r;
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r; // the command has the quotes around it
}
std::string fill(const std::string& command, const std::vector<std::string>& files) {
    std::string r;
    size_t k = 0;
    for (size_t i = 0; i < command.size(); ++i) {
        if (command.compare(i, 2, "%s") == 0 && k < files.size()) r += quoted(files[k++]), ++i;
        else r += command[i];
    }
    return r;
}
int shell(const std::string& command) {
    std::fflush(stdout);
    Spawn s;
    s.argv = {"/bin/sh", "-c", command};
    s.in = 0;
    return run(s);
}
int key() {
    std::fflush(stdout);
    termios old, raw;
    bool tty = isatty(0) && !tcgetattr(0, &old);
    if (tty) {
        raw = old;
        cfmakeraw(&raw);
        raw.c_oflag = old.c_oflag;
        tcsetattr(0, TCSADRAIN, &raw);
    }
    char c = 0;
    ssize_t n = read(0, &c, 1);
    if (tty) tcsetattr(0, TCSADRAIN, &old);
    return n == 1 && c != 3 ? c : 'q'; // Ctrl-C arrives as a character here
}

class Dispatch {
public:
    explicit Dispatch(const Config& c) : cfg_(c) {
        for (auto& l : cfg_.lines(cfg_.host("/etc/dispatch-conf.conf"))) {
            size_t e = l.find('=');
            if (e == std::string::npos) continue;
            std::string v(trim(sv(l).substr(e + 1)));
            if (v.size() > 1 && (v[0] == '"' || v[0] == '\'') && v.back() == v[0]) v = v.substr(1, v.size() - 2);
            opt_[std::string(trim(sv(l).substr(0, e)))] = v;
        }
        archive_ = value("archive-dir", "/etc/config-archive");
        for (sv x : {"${EPREFIX}", "$EPREFIX"})
            if (sv(archive_).starts_with(x)) archive_.erase(0, x.size());
        archive_ = cfg_.host(archive_);
        if (value("use-rcs", "no") == "yes") fail("use-rcs=yes in /etc/dispatch-conf.conf is not supported, only the plain archive");
        if (!exists(archive_)) make_dirs(archive_, 0700), chmod(archive_.c_str(), 0700);
        tmp_ = "/tmp/alm-dispatch.XXXXXX";
        if (!mkdtemp(tmp_.data())) fail_errno("mkdtemp");
        if (auto l = value("log-file", ""); !l.empty()) {
            log_ = cfg_.host(l);
            struct stat st;
            if (!lstat(log_.c_str(), &st) && S_ISREG(st.st_mode)) {
                unlink((log_ + ".old").c_str());
                clone_file(log_, log_ + ".old", st);
            }
            write_file(log_, "", 0600);
        }
    }
    ~Dispatch() {
        try {
            remove_tree(tmp_);
        } catch (const std::exception&) {}
    }
    int go(const std::vector<std::string>& paths);

private:
    const Config& cfg_;
    std::map<std::string, std::string> opt_;
    std::string archive_, tmp_, log_;

    std::string value(const std::string& k, const std::string& other) const {
        auto it = opt_.find(k);
        return it == opt_.end() ? other : it->second;
    }
    static std::string merged_name(const std::string& fresh) {
        std::string n = base_name(fresh);
        return dir_name(fresh) + "/._mrg" + n.substr(5);
    }
    std::string kept(const Conf& c) const { return archive_ + c.current.substr(cfg_.root.size()); }
    // Something diff can show for links, directories and what is not there.
    std::string plain(const std::string& f, int side) {
        struct stat st;
        bool there = !lstat(f.c_str(), &st);
        if (there && S_ISREG(st.st_mode)) return f;
        std::string t = tmp_ + "/" + std::to_string(side);
        write_file(t, !there ? "(does not exist)\n" : S_ISLNK(st.st_mode) ? "SYM: -> " + link_target(f) + "\n" : S_ISDIR(st.st_mode) ? "DIR\n" : "DEV\n", 0600);
        return t;
    }
    Captured diff(const std::string& a, const std::string& b) {
        Spawn s;
        if (!link_target(a).empty() && is_regular(b) && is_regular(real_path(a))) s.argv = {"diff", "-Nu", b, b}; // the file replaces a link to it
        else s.argv = {"diff", "-Nu", plain(a, 0), plain(b, 1)};
        return capture(s);
    }
    static bool is_regular(const std::string& f) {
        struct stat st;
        return !lstat(f.c_str(), &st) && S_ISREG(st.st_mode);
    }
    static void copy(const std::string& from, const std::string& to) {
        struct stat st;
        if (lstat(from.c_str(), &st) || !(S_ISREG(st.st_mode) || S_ISLNK(st.st_mode))) return;
        unlink(to.c_str());
        if (S_ISLNK(st.st_mode)) {
            if (symlink(link_target(from).c_str(), to.c_str())) fail_errno("cannot write " + to);
        } else clone_file(from, to, st);
    }
    // x becomes x.1, x.1 becomes x.2, up to 9.
    static void rotate(const std::string& f) {
        int top = 1;
        while (top < 9 && exists(f + "." + std::to_string(top))) ++top;
        std::string last = f + "." + std::to_string(top);
        if (is_dir(last)) {
            if (std::string t = last + "-" + std::to_string(getpid()); rename(last.c_str(), t.c_str())) fail_errno("cannot move " + last);
        } else unlink(last.c_str());
        for (int i = top; i > 1; --i)
            if (rename((f + "." + std::to_string(i - 1)).c_str(), (f + "." + std::to_string(i)).c_str())) fail_errno("cannot move " + f);
        if (rename(f.c_str(), (f + ".1").c_str())) fail_errno("cannot move " + f);
    }
    void hook(const std::string& kind, const std::string& file = {}) {
        for (auto& h : list_dir(cfg_.host("/etc/portage/conf-update.d"))) {
            std::string f = cfg_.host("/etc/portage/conf-update.d/") + h;
            if (is_dir(f) || h.ends_with("~") || access(f.c_str(), X_OK)) continue;
            std::vector<std::string> v{f, kind};
            if (!file.empty()) v.push_back(file);
            if (run(v)) std::fprintf(stderr, " * %s failed\n", f.c_str());
        }
    }
    std::vector<Conf> find(const std::vector<std::string>& paths);
    bool ask_about(const Conf& c, const Protect& protect, std::vector<std::string>& frozen);
    void accept(const std::string& from, const Conf& c);
    void settle(const Conf& c) { // what was new is now what the package came with
        std::string n = kept(c) + ".dist.new", d = kept(c) + ".dist";
        if (!exists(n)) return;
        if (is_dir(d) && link_target(d).empty()) rotate(d);
        if (rename(n.c_str(), d.c_str())) fail_errno("cannot move " + n);
    }
};

std::vector<Conf> Dispatch::find(const std::vector<std::string>& paths) {
    std::map<std::string, std::vector<std::string>> found;
    std::vector<std::string> order;
    auto look = [&](const std::string& f, const std::string& only) {
        std::string n = base_name(f);
        if (n.size() < 11 || !n.starts_with("._cfg") || n[9] != '_' || n.find_first_not_of("0123456789", 5) != 9 || n.ends_with("~") || n.ends_with(".bak")) return;
        if (!only.empty() && n.substr(10) != only) return;
        auto& v = found[dir_name(f) + "/" + n.substr(10)];
        if (v.empty()) order.push_back(dir_name(f) + "/" + n.substr(10));
        if (std::find(v.begin(), v.end(), f) == v.end()) v.push_back(f);
    };
    for (auto& p : paths) {
        std::string top = cfg_.root + p;
        while (top.size() > 1 && top.ends_with("/")) top.pop_back();
        if (is_dir(top)) {
            std::function<void(const std::string&)> walk = [&](const std::string& d) {
                for (auto& n : list_all(d)) {
                    struct stat st;
                    if (lstat((d + "/" + n).c_str(), &st)) continue;
                    if (!S_ISDIR(st.st_mode)) look(d + "/" + n, "");
                    else if (n[0] != '.') walk(d + "/" + n);
                }
            };
            walk(top);
        } else if (is_dir(dir_name(top))) {
            for (auto& n : list_all(dir_name(top))) look(dir_name(top) + "/" + n, base_name(top));
        }
    }
    std::vector<Conf> r;
    for (auto& cur : order) { // the last proposal counts, older ones go
        auto& v = found[cur];
        std::sort(v.begin(), v.end());
        for (size_t i = 0; i + 1 < v.size(); ++i) unlink(merged_name(v[i]).c_str()), unlink(v[i].c_str());
        r.push_back({cur, v.back()});
    }
    return r;
}

void Dispatch::accept(const std::string& from, const Conf& c) {
    if (!log_.empty()) append_file(log_, diff(c.current, from).out + "\n");
    hook("pre-update", c.current);
    if (rename(from.c_str(), c.current.c_str())) fail_errno("cannot move " + from + " to " + c.current);
    hook("post-update", c.current);
}

// Settles what needs no question; true when a person has to decide.
bool Dispatch::ask_about(const Conf& c, const Protect& protect, std::vector<std::string>& frozen) {
    std::string merged = merged_name(c.fresh), old = kept(c), dist = old + ".dist";
    make_dirs(dir_name(old));
    if (exists(old) && !diff(c.current, old).out.empty()) rotate(old);
    copy(c.current, old);
    if (std::string n = dist + ".new"; is_dir(n) && link_target(n).empty()) rotate(n);
    copy(c.fresh, dist + ".new");
    bool conflict = false;
    if (is_regular(c.current) && is_regular(c.fresh) && is_regular(dist)) { // keep the user's changes
        Spawn s;
        s.argv = {"diff3", "-mE", c.current, dist, c.fresh};
        auto r = capture(s);
        conflict = r.status != 0;
        struct stat st;
        lstat(c.fresh.c_str(), &st);
        write_file(merged, r.out, st.st_mode & 07777);
        if (lchown(merged.c_str(), st.st_uid, st.st_gid)) fail_errno("chown " + merged);
        chmod(merged.c_str(), st.st_mode & 07777);
    }
    bool untouched = exists(dist) && diff(c.current, dist).out.empty();
    std::string use = c.fresh;
    if (exists(merged)) {
        bool same = conflict || diff(c.fresh, merged).out.empty();
        // The same update was merged before: there is nothing new in it.
        if (!same && value("ignore-previously-merged", "no") != "yes" && exists(dist) && diff(dist, c.fresh).out.empty()) same = true;
        if (same) unlink(merged.c_str());
        else use = merged;
    }
    auto d = diff(c.current, use);
    bool only_cvs = d.status < 2, only_comments = d.status < 2;
    if (d.status < 2)
        each_line(d.out, [&](sv l) {
            if (l.size() < 2 || (l[0] != '+' && l[0] != '-') || l[1] == '+' || l[1] == '-') return;
            if (l.find("# $Header:") == sv::npos) only_cvs = false;
            sv t = trim(l.substr(1));
            if (!t.empty() && t[0] != '#') only_comments = false;
        });
    if (d.out.empty()) {
        unlink(c.fresh.c_str());
        settle(c);
        unlink(merged.c_str());
        return false;
    }
    bool is_frozen = false;
    each_word(value("frozen-files", ""), [&](sv f) { is_frozen = is_frozen || cfg_.root + std::string(f) == c.current; });
    if (is_frozen) {
        frozen.push_back(c.current);
        unlink(c.fresh.c_str());
        unlink(merged.c_str());
        return false;
    }
    if ((untouched && value("replace-unmodified", "no") == "yes") || (only_cvs && value("replace-cvs", "yes") == "yes") ||
        (only_comments && value("replace-wscomments", "no") == "yes") || !protect.covers(c.current)) {
        accept(use, c);
        settle(c);
        unlink(use == merged ? c.fresh.c_str() : merged.c_str());
        return false;
    }
    return true;
}

int Dispatch::go(const std::vector<std::string>& paths) {
    hook("pre-session");
    Protect protect(cfg_.root, join(paths), cfg_.get("CONFIG_PROTECT_MASK"));
    std::vector<std::string> frozen;
    std::vector<Conf> open;
    int settled = 0;
    for (auto& c : find(paths))
        if (ask_about(c, protect, frozen)) open.push_back(c);
        else ++settled;
    std::string pager = value("pager", "");
    if (pager.empty() && getenv("PAGER")) pager = getenv("PAGER");
    std::string first(pager.substr(0, pager.find(' ')));
    if (first.empty() || !in_path(first) || base_name(first) == "cat") pager.clear();
    else if (base_name(first) == "less") pager += " " + value("less-opts", "");
    auto show = [&](const std::string& a, const std::string& b) {
        shell(fill(value("diff", "diff -Nu '%s' '%s'"), {plain(a, 0), plain(b, 1)}) + (pager.empty() ? "" : " | " + pager));
    };
    for (size_t i = 0; i < open.size(); ++i) {
        auto& c = open[i];
        std::string merged = merged_name(c.fresh), use = exists(merged) ? merged : c.fresh;
        bool against = false;
        for (bool next = false; !next;) {
            if (isatty(1)) std::fputs("\033[H\033[2J", stdout);
            if (std::exchange(against, false) && exists(merged)) show(c.fresh, merged);
            else show(c.current, use);
            std::printf("\n>> (%zu of %zu) -- %s%s\n", i + 1, open.size(), c.current.c_str(), use == merged ? "  (your changes merged into the new version)" : "");
            std::fputs(">> q quit, h help, n next, e edit-new, z zap-new, u use-new\n   m merge, t toggle-merge, l look-merge: ", stdout);
            int k;
            while (!std::strchr("qhtnmlezu", k = key()) || !k) {}
            std::puts("");
            switch (k) {
            case 'q': hook("post-session"); return 0;
            case 'h':
                std::fputs("\n  u -- use the new version and continue\n  z -- zap (delete) the new version and continue\n"
                           "  n -- go to the next file, leave this one as it is\n  e -- edit the new version\n"
                           "  m -- merge the two by hand\n  l -- what merging changed in the new version\n"
                           "  t -- switch between the merged and the plain new version\n  q -- quit\n\nany key goes back: ",
                           stdout);
                key();
                break;
            case 't': use = use == merged ? c.fresh : exists(merged) ? merged : use; break;
            case 'n': next = true; break;
            case 'l': against = true; break;
            case 'e': shell(std::string(getenv("EDITOR") ? getenv("EDITOR") : "nano") + fill(" '%s'", {use})); break;
            case 'm': {
                std::string out = tmp_ + "/" + base_name(c.current);
                if (shell(fill(value("merge", "sdiff --suppress-common-lines --output='%s' '%s' '%s'"), {out, c.current, use})) > 1 || !exists(out)) {
                    std::puts("Merging did not work.");
                    break;
                }
                struct stat st;
                lstat(c.fresh.c_str(), &st);
                write_file(merged, read_file(out).value_or(""), st.st_mode & 07777);
                if (lchown(merged.c_str(), st.st_uid, st.st_gid)) fail_errno("chown " + merged);
                chmod(merged.c_str(), st.st_mode & 07777);
                unlink(out.c_str());
                use = merged;
                break;
            }
            case 'z':
                unlink(c.fresh.c_str());
                unlink(merged.c_str());
                next = true;
                break;
            case 'u':
                accept(use, c);
                settle(c);
                unlink(use == merged ? c.fresh.c_str() : merged.c_str());
                next = true;
            }
        }
    }
    if (settled) std::printf(" * %d files needed no question.\n", settled);
    for (auto& f : frozen) std::printf(" * frozen, the new version was dropped: %s\n", f.c_str());
    if (!settled && open.empty()) std::puts(" * No configuration file has a new version waiting.");
    hook("post-session");
    return 0;
}
} // namespace

int dispatch_command(const std::vector<std::string>& a) {
    if (!a.empty() && a[0].starts_with("-"))
        return std::puts("alm dispatch-conf [PATH...]\nGoes through the new versions of configuration files (._cfg0000_NAME) below the protected directories."), a[0] == "-h" || a[0] == "--help" ? 0 : 2;
    if (geteuid()) fail("only root can do this");
    Config cfg("");
    std::vector<std::string> paths = a;
    if (paths.empty()) each_word(cfg.get("CONFIG_PROTECT"), [&](sv w) { paths.emplace_back(w); });
    return Dispatch(cfg).go(paths);
}
} // namespace rp
