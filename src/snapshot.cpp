// The repository as a daily archive over HTTP, for networks that let neither rsync nor git through.
#include "commands.hpp"
#include "fetch.hpp"
#include "hash.hpp"
#include "sync.hpp"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <unistd.h>

namespace rp {
static std::string day(std::time_t t) {
    char b[16];
    std::tm tm;
    gmtime_r(&t, &tm);
    std::strftime(b, sizeof b, "%Y%m%d", &tm);
    return b;
}

// The first number in the text, or -1.
static long long number(sv t) {
    auto w = words(t);
    if (w.empty() || w[0].empty() || w[0].size() > 15 || w[0].find_first_not_of("0123456789") != sv::npos) return -1;
    return std::atoll(std::string(w[0]).c_str());
}

static void say(const std::string& s) { std::fprintf(stderr, " * %s\n", s.c_str()); }

static bool good_signature(const std::string& file, const std::string& sig, const std::string& key, const std::string& server, const std::string& tmp) {
    if (key.empty() || !exists(key)) return say("the key " + (key.empty() ? "is not set (sync-openpgp-key-path)" : key + " does not exist; it comes with sec-keys/openpgp-keys-gentoo-release")), false;
    if (in_path("gemato")) { // also asks whether the key was revoked
        std::vector<std::string> a{"gemato", "openpgp-verify-detached", "-K", key};
        for (const char* v : {"http_proxy", "https_proxy"})
            if (const char* p = getenv(v); p && *p) {
                a.insert(a.end(), {"--proxy", p});
                break;
            }
        if (!server.empty()) a.insert(a.end(), {"--keyserver", server});
        a.insert(a.end(), {"--", sig, file});
        return !run(a);
    }
    say("app-portage/gemato is not installed, so gpg checks the signature; it does not learn about revoked keys");
    std::string home = tmp + "/keyring";
    make_dirs(home, 0700);
    auto gpg = [&](std::vector<std::string> a) {
        Spawn s;
        s.argv = {"gpg", "--homedir", home, "--batch", "--no-tty", "--no-autostart", "--status-fd", "1"};
        s.argv.insert(s.argv.end(), a.begin(), a.end());
        return capture(s);
    };
    if (gpg({"--import", "--", key}).status) return say("gpg cannot read " + key), false;
    auto r = gpg({"--trust-model", "always", "--verify", "--", sig, file}); // nothing but that key is in this keyring
    auto has = [&](const char* w) { return ("\n" + r.out).find(std::string("\n[GNUPG:] ") + w + " ") != std::string::npos; };
    return !r.status && has("GOODSIG") && has("VALIDSIG") && !has("BADSIG") && !has("REVKEYSIG") && !has("EXPKEYSIG");
}

bool sync_snapshot(const Context& ctx, const Repo& repo, const SnapshotOptions& o) {
    const Config& cfg = ctx.cfg;
    if (exists(repo.path + "/.git")) return say(repo.path + " is a git repository; a snapshot would destroy it"), false;
    if (!in_path("rsync")) return say("net-misc/rsync is needed"), false;
    if (repo.name.empty() || repo.name.find('/') != std::string::npos) return false;

    make_dirs(ctx.tmp);
    std::string tmp = ctx.tmp + "/webrsync-XXXXXX";
    if (!mkdtemp(tmp.data())) fail_errno("cannot make a directory below " + ctx.tmp);
    chmod(tmp.c_str(), 0711); // the user that downloads has to get through
    struct Gone {
        std::string dir;
        ~Gone() { remove_tree(dir); }
    } gone{tmp};
    Fetcher fetcher(ctx);
    const std::string keep = o.keep ? ctx.distdir() : "";

    std::string stamp_file = repo.path + "/metadata/timestamp.x";
    long long have = 0;
    if (auto t = read_file(stamp_file); t && (have = number(*t)) < 0) return say("cannot read the time in " + stamp_file), false;

    // Brings the archive of one day to `tmp`; empty when no mirror has a good one.
    auto bring = [&](const std::string& date, bool revert) -> std::string {
        bool any = false;
        std::string found;
        std::vector<std::string> names;
        for (auto& n : {repo.name, std::string("portage")})
            for (const char* e : {".tar.xz", ".tar.bz2"})
                if (std::string f = n + "-" + date + e; std::find(names.begin(), names.end(), f) == names.end()) names.push_back(f);
        each_word(cfg.get("GENTOO_MIRRORS"), [&](sv w) {
            std::string mirror(w);
            while (mirror.ends_with("/")) mirror.pop_back();
            any = true;
            if (!found.empty() || interrupted()) return;
            say("Looking for the snapshot of " + date + " on " + mirror);
            for (auto& n : names) {
                std::string dl = tmp + "/dl", f = dl + "/" + n;
                remove_tree(dl), make_dirs(dl);
                bool ok = true;
                for (const char* e : {".md5sum", ".gpgsig", ""}) // what was kept from an earlier time will do as well
                    if (struct stat st; keep.empty() || stat((keep + "/" + n + e).c_str(), &st) || !S_ISREG(st.st_mode) || !st.st_size) ok = false;
                if (ok) ok = !run({"cp", "--", keep + "/" + n + ".md5sum", keep + "/" + n + ".gpgsig", keep + "/" + n, dl + "/"});
                auto whole = [&] { return md5_file(f) == trim(words(read_file(f + ".md5sum").value_or("") + " -")[0]); };
                bool kept = ok && whole();
                if (!kept) {
                    if (ctx.root && ctx.uid && chown(dl.c_str(), ctx.uid, ctx.gid)) {}
                    ok = true;
                    for (const char* e : {".md5sum", ".gpgsig", ""}) {
                        struct stat st;
                        if (!ok || interrupted()) break;
                        ok = fetcher.download(mirror + "/snapshots/" + n + e, f + e) && !stat((f + e).c_str(), &st) && st.st_size;
                    }
                    // From here on nobody else may touch the files, or what is checked would not be what is unpacked.
                    if (ctx.root)
                        for (const char* e : {"/", ".md5sum", ".gpgsig", ""})
                            if (lchown((*e == '/' ? dl : f + e).c_str(), 0, 0)) {}
                    if (!ok) continue;
                    if (!whole()) {
                        say(n + " does not match its checksum");
                        continue;
                    }
                }
                if (o.verify && !good_signature(f, f + ".gpgsig", o.key, o.server, tmp)) fail("the signature of " + n + " could not be verified");
                Spawn t;
                t.argv = {"tar", "--wildcards", "-xOf", f, "*/metadata/timestamp.x"};
                long long made = number(capture(t).out);
                if (made < 0) fail("there is no time in " + n);
                if (!revert && made < have) {
                    say("the repository is newer than this snapshot");
                    continue;
                }
                if (revert) { // is it of the day it claims to be?
                    std::tm tm{};
                    strptime(date.c_str(), "%Y%m%d", &tm);
                    if (std::time_t d = timegm(&tm); made < d || made > d + 2 * 86400) {
                        say("this snapshot is of another day than it says");
                        continue;
                    }
                }
                if (!keep.empty() && !kept) make_dirs(keep), run({"cp", "--", f + ".md5sum", f + ".gpgsig", f, keep + "/"});
                found = f;
                return;
            }
        });
        if (!any) fail("GENTOO_MIRRORS is empty");
        return found;
    };

    std::string file;
    if (!o.revert.empty()) {
        if (o.revert.size() != 8 || o.revert.find_first_not_of("0123456789") != std::string::npos) fail("a day is written as YYYYMMDD: " + o.revert);
        file = bring(o.revert, true);
    } else {
        // The archive of a day is made at 00:45 UTC of the next one, and is there from about 01:00.
        std::time_t now = std::time(nullptr), today = now - now % 86400;
        if (now % 86400 < 3600) today -= 86400;
        for (int back = 1; back <= 40 && file.empty() && !interrupted(); ++back) {
            long long about = today - (back - 1) * 86400LL + 2700;
            if (have > about - 7200) {
                say("The repository is as new as the latest snapshot (" + day(today - back * 86400LL) + ").");
                return true;
            }
            file = bring(day(today - back * 86400LL), false);
        }
    }
    if (file.empty()) return say("no snapshot was found"), false;

    say("Unpacking " + base_name(file));
    std::string tree = tmp + "/tree";
    make_dirs(tree);
    if (run({"tar", "--strip-components=1", "--no-same-owner", "-xf", file, "-C", tree})) return say("cannot unpack it"), false;
    if (!exists(tree + "/profiles/repo_name") || !exists(tree + "/metadata/timestamp.x")) return say("this is not a repository; nothing was changed"), false;
    struct stat st;
    bool there = !stat(repo.path.c_str(), &st);
    if (ctx.root) {
        bool same = there && (" " + squeeze(cfg.get("FEATURES")) + " ").find(" usersync ") != std::string::npos;
        uid_t u = same ? st.st_uid : ctx.uid;
        gid_t g = same ? st.st_gid : ctx.gid;
        if (run({"chown", "-R", std::to_string(u) + ":" + std::to_string(g), tree})) return false;
    }
    make_dirs(repo.path);
    say("Updating " + repo.path);
    std::vector<std::string> a{"rsync"};
    each_word(cfg.get("PORTAGE_RSYNC_OPTS", "--recursive --links --safe-links --perms --times --omit-dir-times --force --whole-file --delete --timeout=180 "
                                            "--exclude=/distfiles --exclude=/local --exclude=/packages --exclude=/.git"),
              [&](sv w) {
                  if (w != "--stats" && w != "--compress") a.emplace_back(w);
              });
    each_word(cfg.get("PORTAGE_RSYNC_EXTRA_OPTS"), [&](sv w) { a.emplace_back(w); });
    if (ctx.root) a.insert(a.end(), {"--owner", "--group"});
    a.insert(a.end(), {"--", tree + "/", repo.path + "/"});
    if (run(a)) return say("rsync could not bring " + repo.path + " up to date"), false;
    return true;
}

int webrsync_command(const std::vector<std::string>& args) {
    SnapshotOptions o;
    for (size_t i = 0; i < args.size(); ++i) {
        auto& a = args[i];
        if (a.starts_with("--revert=")) o.revert = a.substr(9);
        else if (a == "--revert" && i + 1 < args.size()) o.revert = args[++i];
        else if (a == "--no-pgp-verify") o.verify = false;
        else if (a == "-k" || a == "--keep") o.keep = true;
        else if (a == "-q" || a == "--quiet" || a == "-v" || a == "--verbose") {}
        else {
            std::puts("Brings the main repository up to date from a daily snapshot.\n\n"
                      "  --revert=YYYYMMDD  go back to the snapshot of that day\n"
                      "  --no-pgp-verify    do not check the signature\n"
                      "  -k, --keep         keep the archive in DISTDIR");
            return a == "-h" || a == "--help" ? 0 : 1;
        }
    }
    Config::may_lack_repository = true;
    Config cfg("");
    Config::may_lack_repository = false;
    Context ctx(cfg);
    for (auto* all : {&cfg.repos, &cfg.absent})
        for (auto& r : *all)
            if (r.name == "gentoo") {
                auto opt = [&](const char* k) { return r.opts.contains(k) ? r.opts.at(k) : std::string(); };
                if (auto t = opt("sync-type"); !t.empty() && t != "rsync" && t != "webrsync") fail("the repository is synchronised with " + t);
                o.key = opt("sync-openpgp-key-path"), o.server = opt("sync-openpgp-keyserver");
                handle_signals();
                return sync_snapshot(ctx, r, o) ? 0 : 1;
            }
    fail("there is no repository called gentoo");
}
} // namespace rp
