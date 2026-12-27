#include "sync.hpp"
#include "declare.hpp"

#include "version.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <set>
#include <unistd.h>

namespace rp {
static bool yes(const std::string& s, bool other) {
    if (s.empty()) return other;
    return s == "yes" || s == "true" || s == "1" || s == "on";
}

int sync_repos(const Context& ctx, const std::vector<std::string>& names) {
    const Config& cfg = ctx.cfg;
    int bad = 0, done = 0;
    std::vector<const Repo*> all;
    for (auto& r : cfg.repos) all.push_back(&r);
    for (auto& r : cfg.absent) all.push_back(&r);
    for (auto* rp : all) {
        auto& r = *rp;
        auto opt = [&](const std::string& k) { return r.opts.contains(k) ? r.opts.at(k) : std::string(); };
        std::string type = opt("sync-type"), uri = opt("sync-uri");
        if (names.empty() ? type.empty() || !yes(opt("auto-sync"), true) : std::none_of(names.begin(), names.end(), [&](auto& n) { return n == r.name || n == r.section; })) continue;
        ++done;
        std::fprintf(stderr, ">>> Syncing repository '%s' into '%s'...\n", r.name.c_str(), r.path.c_str());
        // The repository belongs to whoever owns its directory; git and rsync run as that user.
        struct stat st;
        bool there = !stat(r.path.c_str(), &st);
        Spawn s;
        if (there && ctx.root && st.st_uid != 0) s.drop = true, s.uid = st.st_uid, s.gid = st.st_gid, s.groups = {st.st_gid};
        Env env;
        for (char** x = environ; *x; ++x)
            if (std::string e = *x; e.find('=') != std::string::npos) env[e.substr(0, e.find('='))] = e.substr(e.find('=') + 1);
        env["GIT_TERMINAL_PROMPT"] = "0";
        if (s.drop) env["HOME"] = ctx.tmp;
        s.env = &env;
        auto git = [&](std::vector<std::string> a) {
            a.insert(a.begin(), {"git", "-c", "safe.directory=" + r.path, "-C", r.path});
            s.argv = std::move(a);
            return run(s);
        };
        auto ask = [&](std::vector<std::string> a) {
            a.insert(a.begin(), {"git", "-c", "safe.directory=" + r.path, "-C", r.path});
            s.argv = std::move(a);
            auto c = capture(s);
            return c.status ? std::string() : std::string(trim(c.out));
        };
        bool ok = false;
        if (type == "git") {
            std::string depth = opt("sync-depth");
            if (depth.empty()) depth = "1";
            bool check = yes(opt("sync-git-verify-commit-signature"), false);
            if (!exists(r.path + "/.git")) {
                make_dirs(r.path);
                if (!list_all(r.path).empty()) {
                    std::fprintf(stderr, "!!! %s is not empty and not a git repository; move it away, then alm --sync %s fetches it\n", r.path.c_str(), r.name.c_str());
                } else {
                    s.argv = {"git", "clone"};
                    if (depth != "0") s.argv.insert(s.argv.end(), {"--depth", depth});
                    s.argv.insert(s.argv.end(), {"--", uri, r.path});
                    ok = !run(s);
                }
            } else {
                std::string branch = ask({"rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{upstream}"});
                std::string remote = branch.substr(0, branch.find('/'));
                std::string was = ask({"rev-parse", "HEAD"});
                if (branch.empty()) std::fprintf(stderr, "!!! the branch follows no remote\n");
                else {
                    std::vector<std::string> f{"fetch", remote};
                    if (depth != "0" && exists(r.path + "/.git/shallow")) f.insert(f.end(), {"--depth", depth});
                    ok = !git(f);
                    // Own changes are never thrown away.
                    std::string dirty = ask({"status", "--porcelain", "--untracked-files=no"});
                    if (ok && !dirty.empty()) std::fprintf(stderr, "!!! there are local changes, so nothing was updated:\n%s\n", dirty.c_str()), ok = false;
                    if (ok && check && git({"verify-commit", branch})) std::fprintf(stderr, "!!! the new commit is not signed by a trusted key\n"), ok = false;
                    if (ok && ask({"rev-parse", branch}) != was) {
                        bool shallow = exists(r.path + "/.git/shallow");
                        std::string ahead = shallow ? "" : ask({"rev-list", "--count", branch + "..HEAD"});
                        if (!ahead.empty() && ahead != "0") std::fprintf(stderr, "!!! there are local commits, so nothing was updated\n"), ok = false;
                        else ok = !git(shallow ? std::vector<std::string>{"reset", "--keep", branch} : std::vector<std::string>{"merge", "--ff-only", branch});
                    }
                }
            }
        } else if (type == "rsync") {
            while (uri.ends_with("/")) uri.pop_back();
            make_dirs(r.path);
            // A fresh copy first and the switch after it is verified, when that is asked for.
            bool verify = yes(opt("sync-rsync-verify-metamanifest"), false);
            std::string to = r.path, part = dir_name(r.path) + "/." + base_name(r.path) + ".unverified";
            s.argv = {"rsync", "--recursive", "--links", "--safe-links", "--perms", "--times", "--omit-dir-times", "--compress", "--force", "--whole-file",
                      "--delete", "--stats", "--human-readable", "--timeout=180", "--exclude=/distfiles", "--exclude=/local", "--exclude=/packages",
                      "--exclude=/.tmp-unverified-download-quarantine", "--filter=H_**/files/.git"};
            each_word(cfg.get("PORTAGE_RSYNC_EXTRA_OPTS"), [&](sv w) { s.argv.emplace_back(w); });
            each_word(opt("sync-rsync-extra-opts"), [&](sv w) { s.argv.emplace_back(w); });
            if (verify) {
                // Beside the repository, not inside: gemato would take the Manifest of the directory above for the top one.
                to = part;
                make_dirs(part);
                if (s.drop && chown(part.c_str(), s.uid, s.gid)) {}
                s.argv.insert(s.argv.end(), {"--link-dest=" + r.path});
            }
            s.argv.push_back(uri + "/"), s.argv.push_back(to + "/");
            int tries = std::max(1, std::atoi(cfg.get("PORTAGE_RSYNC_RETRIES", "3").c_str()));
            for (int k = 0; k < tries && !ok && !interrupted(); ++k) ok = !run(s);
            if (ok && verify) {
                Spawn v = s;
                v.argv = {"gemato", "verify", "-s", "--openpgp-key", opt("sync-openpgp-key-path"), part};
                if (!in_path("gemato")) std::fprintf(stderr, "!!! app-portage/gemato is needed to verify the repository\n"), ok = false;
                else ok = !run(v);
                if (ok) {
                    s.argv = {"rsync", "-a", "--delete", "--exclude=/distfiles", "--exclude=/local", "--exclude=/packages",
                              "--exclude=/.tmp-unverified-download-quarantine", part + "/", r.path + "/"};
                    ok = !run(s);
                }
                if (ok) remove_tree(part);
                else std::fprintf(stderr, "!!! %s was left as it was; the unverified download is in %s\n", r.path.c_str(), part.c_str());
            }
        } else if (type == "webrsync") {
            SnapshotOptions o;
            o.verify = yes(opt("sync-webrsync-verify-signature"), false);
            o.keep = yes(opt("sync-webrsync-keep-snapshots"), false);
            o.key = opt("sync-openpgp-key-path"), o.server = opt("sync-openpgp-keyserver");
            if (!o.verify) std::fprintf(stderr, " * The signature is not checked, because sync-webrsync-verify-signature is off.\n");
            try {
                ok = sync_snapshot(ctx, r, o);
            } catch (const std::exception& e) {
                std::fprintf(stderr, "!!! %s\n", e.what());
            }
        } else {
            std::fprintf(stderr, "!!! sync-type %s is not supported\n", type.c_str());
        }
        if (ok)
            for (std::string dir : {std::string("/etc/portage/repo.postsync.d"), std::string("/usr/lib/portage/repo.postsync.d")})
                for (auto& h : list_dir(cfg.host(dir)))
                    if (std::string f = cfg.host(dir) + "/" + h; !access(f.c_str(), X_OK)) run({f, r.name, uri, r.path});
        if (!ok) ++bad, std::fprintf(stderr, "!!! '%s' was not synchronised\n", r.name.c_str());
    }
    if (!done) std::fprintf(stderr, "No repository to synchronise.\n");
    if (!bad)
        for (auto& h : list_dir(cfg.host("/etc/portage/postsync.d")))
            if (std::string f = cfg.host("/etc/portage/postsync.d") + "/" + h; !access(f.c_str(), X_OK)) run({f});
    return bad || !done ? 1 : 0;
}

void apply_moves(const Config& cfg, Installed& inst) {
    struct Move {
        std::string from, to, atom; // slotmove: atom, from and to are slots
    };
    std::vector<Move> all;
    for (auto& r : cfg.repos) {
        auto files = list_dir(r.path + "/profiles/updates"); // 1Q-2026: by year, then quarter
        std::sort(files.begin(), files.end(), [](auto& a, auto& b) { return a.substr(std::min<size_t>(3, a.size())) + a < b.substr(std::min<size_t>(3, b.size())) + b; });
        for (auto& f : files)
            for (auto& l : cfg.lines(r.path + "/profiles/updates/" + f)) {
                auto w = words(l);
                if (w.size() == 3 && w[0] == "move") all.push_back({std::string(w[1]), std::string(w[2]), {}});
                else if (w.size() == 4 && w[0] == "slotmove") all.push_back({std::string(w[2]), std::string(w[3]), std::string(w[1])});
            }
    }
    // Later moves may continue earlier ones, so they are applied in order.
    auto rename_in = [&](std::string& text) { // names inside dependency strings
        bool any = false;
        std::string out;
        each_word(text, [&](sv w) {
            std::string s(w);
            for (auto& m : all) {
                size_t at = s.find_first_not_of("!<>=~");
                if (!m.atom.empty() || at == std::string::npos || s.compare(at, m.from.size(), m.from)) continue;
                std::string rest = s.substr(at + m.from.size());
                bool versioned = at > 0 && s.find_first_of("<>=~") != std::string::npos;
                bool end = rest.empty() || rest[0] == ':' || rest[0] == '[' ||
                           (versioned && rest[0] == '-' && rest.size() > 1 && std::isdigit(static_cast<unsigned char>(rest[1])));
                if (end) s = s.substr(0, at) + m.to + rest, any = true;
            }
            out += (out.empty() ? "" : " ") + s;
        });
        if (any) text = out;
        return any;
    };
    Lock lock(cfg.host("/var/db/.pkg.portage_lockfile"), "the package database");
    int n = 0;
    std::vector<Pkg*> pkgs = inst.all;
    for (Pkg* p : pkgs) {
        if (p->dir.empty()) continue;
        std::string cp(p->cp), dir = p->dir.substr(0, p->dir.size() - 1), slot(trim(read_file(dir + "/SLOT").value_or("")));
        std::string cp0 = cp, slot0 = slot;
        for (auto& m : all) {
            if (m.atom.empty()) {
                if (cp == m.from) cp = m.to;
            } else if (auto a = parse_atom(m.atom); a && a->cp == cp && a->matches_version(p->ver)) {
                std::string main = slot.substr(0, slot.find('/'));
                if (main == m.from) slot = m.to + slot.substr(main.size());
            }
        }
        for (const char* k : {"DEPEND", "BDEPEND", "RDEPEND", "IDEPEND", "PDEPEND"})
            if (auto t = read_file(dir + "/" + k)) {
                std::string s(trim(*t));
                if (rename_in(s)) write_file(dir + "/" + k, s + "\n", 0644), ++n;
            }
        if (slot != slot0) write_file(dir + "/SLOT", slot + "\n", 0644), ++n, std::fprintf(stderr, ">>> %s: slot %s -> %s\n", p->cpv().c_str(), slot0.c_str(), slot.c_str());
        if (cp != cp0) {
            std::string cat = cp.substr(0, cp.find('/')), pf = cp.substr(cp.find('/') + 1) + "-" + p->ver, to = cfg.host("/var/db/pkg/") + cat + "/" + pf;
            if (exists(to)) continue;
            std::string old_pf = p->pf();
            make_dirs(dir_name(to));
            if (rename(dir.c_str(), to.c_str())) fail_errno("cannot move " + dir);
            write_file(to + "/CATEGORY", cat + "\n", 0644);
            write_file(to + "/PF", pf + "\n", 0644);
            if (pf != old_pf && exists(to + "/" + old_pf + ".ebuild")) rename((to + "/" + old_pf + ".ebuild").c_str(), (to + "/" + pf + ".ebuild").c_str());
            rmdir(dir_name(dir).c_str());
            std::fprintf(stderr, ">>> %s is now %s\n", p->cpv().c_str(), (cat + "/" + pf).c_str());
            inst.remove(p);
            inst.add(cfg, cat, pf);
            ++n;
        }
    }
    std::string world = cfg.host("/var/lib/portage/world");
    if (auto t = read_file(world)) {
        std::string s = *t;
        Wanted now;
        each_word(*t, [&](sv x) {
            if (std::string y(x); rename_in(y)) now.renamed.emplace_back(x, y);
        });
        if (rename_in(s)) {
            std::set<std::string> v;
            each_word(s, [&](sv w) { v.emplace(w); });
            s.clear();
            for (auto& x : v) s += x + "\n";
            write_file(world, s, 0644);
            ++n;
            describe(now, cfg.root);
        }
    }
    if (n) std::fprintf(stderr, ">>> %d package moves applied\n", n);
}
} // namespace rp
