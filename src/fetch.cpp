#include "fetch.hpp"
#include "extras.hpp"

#include "hash.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <random>
#include <set>
#include <unistd.h>

namespace rp {
std::map<std::string, ManifestEntry> read_manifest(const std::string& file) {
    std::map<std::string, ManifestEntry> m;
    auto t = read_file(file);
    if (t) each_line(*t, [&](sv l) {
        auto w = words(l);
        if (w.size() < 5 || (w[0] != "DIST" && w[0] != "EBUILD" && w[0] != "AUX" && w[0] != "MISC")) return;
        ManifestEntry e;
        e.type = w[0];
        e.size = std::strtoull(std::string(w[2]).c_str(), nullptr, 10);
        for (size_t i = 3; i + 1 < w.size(); i += 2) e.sums[std::string(w[i])] = w[i + 1];
        m[(e.type == "DIST" ? "" : e.type + " ") + std::string(w[1])] = std::move(e);
    });
    return m;
}
std::string check_file(const std::string& path, const ManifestEntry& e) {
    struct stat st;
    if (stat(path.c_str(), &st)) return "missing";
    if (uint64_t(st.st_size) != e.size) return "size " + std::to_string(st.st_size) + " instead of " + std::to_string(e.size);
    unsigned which = 0;
    if (e.sums.contains("BLAKE2B")) which |= BLAKE2B;
    if (e.sums.contains("SHA512")) which |= SHA512;
    if (!which && e.sums.contains("SHA256")) which = SHA256;
    if (!which) return "no digest this program knows";
    auto d = digest_file(path, which);
    if (!d) return "unreadable";
    if ((which & BLAKE2B) && d->blake2b != e.sums.at("BLAKE2B")) return "BLAKE2B digest differs";
    if ((which & SHA512) && d->sha512 != e.sums.at("SHA512")) return "SHA512 digest differs";
    if ((which & SHA256) && d->sha256 != e.sums.at("SHA256")) return "SHA256 digest differs";
    return {};
}

static bool is_web_page(const std::string& path) {
    char b[256];
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? 0 : read(fd, b, sizeof b);
    if (fd >= 0) close(fd);
    std::string t;
    for (ssize_t i = 0; i < n; ++i) t += char(std::tolower(static_cast<unsigned char>(b[i])));
    sv s = trim(t);
    return s.starts_with("<!doctype html") || s.starts_with("<html");
}
std::string first_seen_file(const Config& c, const Pkg& p) {
    if (p.repo < 0 || !c.repos[p.repo].exheres) return {};
    return c.root + "/var/lib/alembique/digests/" + c.repos[p.repo].name + "/" + std::string(p.cp);
}

Fetcher::Fetcher(const Context& c) : ctx_(c) {
    each_word(c.cfg.get("GENTOO_MIRRORS", "http://distfiles.gentoo.org"), [&](sv w) {
        while (w.ends_with("/")) w.remove_suffix(1);
        mirrors_.emplace_back(w);
    });
    for (auto& r : c.cfg.repos)
        for (auto& l : c.cfg.lines(r.path + (r.exheres ? "/metadata/mirrors.conf" : "/profiles/thirdpartymirrors"))) {
            auto w = words(l);
            auto& v = third_party_[std::string(w[0])];
            for (size_t i = 1; i < w.size(); ++i) v.emplace_back(w[i]);
        }
    for (auto& l : c.cfg.lines(c.cfg.host("/etc/portage/mirrors"))) {
        auto w = words(l);
        auto& v = third_party_[std::string(w[0])];
        size_t at = 0;
        for (size_t i = 1; i < w.size(); ++i) v.insert(v.begin() + at++, std::string(w[i]));
    }
}

bool Fetcher::download(const std::string& url, const std::string& to, const std::string& log, bool resume) const {
    std::string scheme = url.substr(0, url.find("://")), up;
    for (char c : scheme) up += char(std::toupper(static_cast<unsigned char>(c)));
    std::string base = resume ? "RESUMECOMMAND" : "FETCHCOMMAND";
    std::string cmd = ctx_.cfg.get(base + "_" + up);
    if (cmd.empty()) cmd = ctx_.cfg.get(base);
    if (cmd.empty()) cmd = resume ? "wget -c -t 3 -T 60 --passive-ftp -O \"${DISTDIR}/${FILE}\" \"${URI}\""
                                  : "wget -t 3 -T 60 --passive-ftp -O \"${DISTDIR}/${FILE}\" \"${URI}\"";
    // The command line is split like a shell would, but never given to one: a URL is data.
    std::vector<std::string> argv;
    std::string cur;
    bool some = false;
    char q = 0;
    std::map<std::string, std::string> v{{"DISTDIR", dir_name(to)}, {"FILE", base_name(to)}, {"URI", url}, {"DIGESTS", ""}};
    for (size_t i = 0; i < cmd.size(); ++i) {
        char c = cmd[i];
        if (c == '\\' && q != '\'' && i + 1 < cmd.size()) {
            char n = cmd[i + 1];
            if (!q || n == '"' || n == '\\' || n == '$') {
                cur += n, ++i, some = true;
                continue;
            }
        }
        if (q ? c == q : c == '"' || c == '\'') {
            q = q ? 0 : c, some = true;
            continue;
        }
        if (!q && std::isspace(static_cast<unsigned char>(c))) {
            if (some) argv.push_back(cur);
            cur.clear(), some = false;
            continue;
        }
        if (c == '$' && q != '\'') {
            bool brace = cmd[i + 1] == '{';
            size_t b = i + 1 + brace, e = b;
            while (e < cmd.size() && (std::isalnum(static_cast<unsigned char>(cmd[e])) || cmd[e] == '_')) ++e;
            std::string name = cmd.substr(b, e - b);
            auto it = v.find(name);
            cur += it != v.end() ? it->second : ctx_.cfg.get(name);
            i = brace ? e : e - 1, some = true;
            continue;
        }
        cur += c, some = true;
    }
    if (some) argv.push_back(cur);
    Spawn s;
    s.argv = argv;
    Env e;
    for (char** x = environ; *x; ++x)
        if (const char* eq = strchr(*x, '=')) e[std::string(*x, eq - *x)] = eq + 1;
    e["DISTDIR"] = v["DISTDIR"], e["FILE"] = v["FILE"], e["URI"] = url;
    s.env = &e;
    int fd = -1;
    if (!log.empty()) {
        fd = open(log.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
        s.out = fd;
    }
    // Downloads do not run as root when there is a portage user that may write there.
    bool drop = ctx_.root && ctx_.uid && (" " + squeeze(ctx_.cfg.get("FEATURES")) + " ").find(" userfetch ") != std::string::npos;
    if (drop) {
        struct stat st;
        drop = !stat(dir_name(to).c_str(), &st) &&
               ((st.st_uid == ctx_.uid && (st.st_mode & 0200)) || (st.st_gid == ctx_.gid && (st.st_mode & 0020)) || (st.st_mode & 0002));
        if (drop && !lstat(to.c_str(), &st) && st.st_uid != ctx_.uid && lchown(to.c_str(), ctx_.uid, ctx_.gid)) drop = false;
        s.drop = drop, s.uid = ctx_.uid, s.gid = ctx_.gid, s.groups = ctx_.groups;
    }
    int r = run(s);
    if (fd >= 0) close(fd);
    return r == 0;
}

// Where a mirror keeps a file: "flat", or in a directory named after a hash of its name.
std::string Fetcher::layout_path(const std::string& mirror, const std::string& name) const {
    std::string text;
    {
        std::lock_guard g(lock_);
        auto [it, fresh] = layouts_.try_emplace(mirror);
        if (fresh) {
            if (mirror.starts_with("/")) {
                it->second = read_file(mirror + "/layout.conf").value_or("");
            } else {
                std::string dir = ctx_.distdir() + "/.alm-layout";
                std::string f = dir + "/" + digest(mirror, MD5).md5;
                try {
                    make_dirs(dir, 0775);
                    if (ctx_.root && ctx_.uid && chown(dir.c_str(), ctx_.uid, ctx_.gid)) {}
                    struct stat st;
                    if (stat(f.c_str(), &st) || st.st_mtime + 86400 < time(nullptr)) download(mirror + "/distfiles/layout.conf", f, "/dev/null");
                    it->second = read_file(f).value_or("");
                } catch (const std::exception&) {}
            }
        }
        text = it->second;
    }
    std::string path;
    bool in = false;
    each_line(text, [&](sv l) {
        l = trim(l);
        if (l.starts_with("[")) in = l == "[structure]";
        size_t eq = l.find('=');
        if (!in || eq == sv::npos || !path.empty()) return;
        auto w = words(l.substr(eq + 1));
        if (w.empty()) return;
        if (w[0] == "flat") path = name;
        else if (w[0] == "filename-hash" && w.size() == 3) {
            unsigned which = 0;
            if (w[1] == "BLAKE2B") which = BLAKE2B;
            else if (w[1] == "SHA512") which = SHA512;
            else if (w[1] == "SHA256") which = SHA256;
            else if (w[1] == "MD5") which = MD5;
            if (!which) return;
            auto d = digest(name, which);
            std::string h = which == BLAKE2B ? d.blake2b : which == SHA512 ? d.sha512 : which == SHA256 ? d.sha256 : d.md5, dir;
            size_t at = 0;
            std::string cuts(w[2]);
            for (size_t i = 0; i <= cuts.size();) {
                size_t e = std::min(cuts.find(':', i), cuts.size());
                size_t n = std::atoi(cuts.substr(i, e - i).c_str()) / 4;
                dir += h.substr(at, n) + "/";
                at += n, i = e + 1;
            }
            path = dir + name;
        }
    });
    if (path.empty()) path = name;
    return mirror.starts_with("/") ? mirror + "/" + path : mirror + "/distfiles/" + path;
}
static std::string escaped(const std::string& s) { // '+' and friends in a file name
    std::string r;
    for (unsigned char c : s) {
        if (std::isalnum(c) || std::string_view("-_.~/:").find(char(c)) != sv::npos) r += char(c);
        else {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", c);
            r += b;
        }
    }
    return r;
}
std::vector<std::string> Fetcher::urls(const Job& j, const SourceFile& f) const {
    std::vector<std::string> v;
    // Gentoo's mirrors know nothing about the files of other distributions, only some of the names.
    bool ours = j.pkg.repo < 0 || !ctx_.cfg.repos[j.pkg.repo].exheres;
    if (ours && f.mirror_ok && !j.restrict.contains(sv("primaryuri")))
        for (auto& m : mirrors_) v.push_back(m.starts_with("/") ? layout_path(m, f.name) : escaped(layout_path(m, f.name)));
    static thread_local std::mt19937 rng{std::random_device{}()};
    for (auto& u : f.urls) {
        if (!u.starts_with("mirror://")) {
            if (f.fetch_ok) v.push_back(u);
            continue;
        }
        std::string rest = u.substr(9), name = rest.substr(0, rest.find('/')), path = rest.substr(std::min(rest.size(), name.size() + 1));
        if (name == "gentoo") {
            for (auto& m : mirrors_) v.push_back(m.starts_with("/") ? layout_path(m, base_name(path)) : escaped(layout_path(m, base_name(path))));
            continue;
        }
        auto it = third_party_.find(name);
        if (it == third_party_.end()) continue;
        auto list = it->second;
        std::shuffle(list.begin(), list.end(), rng);
        for (auto m : list) {
            while (m.ends_with("/")) m.pop_back();
            v.push_back(m + "/" + path);
        }
    }
    if (ours && f.mirror_ok && j.restrict.contains(sv("primaryuri")))
        for (auto& m : mirrors_) v.push_back(m.starts_with("/") ? layout_path(m, f.name) : escaped(layout_path(m, f.name)));
    std::vector<std::string> out;
    std::set<std::string> seen;
    for (auto& u : v)
        if (seen.insert(u).second) out.push_back(u);
    return out;
}
std::string Fetcher::find(const std::string& name, const ManifestEntry* e) const {
    std::vector<std::string> dirs{ctx_.distdir()};
    dirs.insert(dirs.end(), ctx_.ro_distdirs.begin(), ctx_.ro_distdirs.end());
    for (auto& d : dirs) {
        struct stat st;
        std::string f = d + "/" + name;
        if (!stat(f.c_str(), &st) && S_ISREG(st.st_mode) && (!e || uint64_t(st.st_size) == e->size)) return f;
    }
    return {};
}
std::optional<uint64_t> Fetcher::total(const Job& j) const {
    auto m = read_manifest(dir_name(j.ebuild) + "/Manifest");
    uint64_t n = 0;
    for (auto& f : j.sources) {
        auto e = m.find(f.name);
        if (e == m.end()) return std::nullopt;
        n += e->second.size;
    }
    return n;
}
uint64_t Fetcher::missing(const Job& j) const {
    auto m = read_manifest(dir_name(j.ebuild) + "/Manifest");
    uint64_t n = 0;
    for (auto& f : j.sources) {
        auto it = m.find(f.name);
        if (it == m.end() || !find(f.name, &it->second).empty()) continue;
        struct stat st;
        uint64_t have = stat((ctx_.distdir() + "/" + f.name).c_str(), &st) ? 0 : st.st_size;
        n += it->second.size > have ? it->second.size - have : it->second.size;
    }
    return n;
}

bool Fetcher::fetch(Job& j, bool check_only) {
    std::string dir = dir_name(j.ebuild), first = first_seen_file(j.cfg, j.pkg);
    auto manifest = read_manifest(dir + "/Manifest");
    std::set<std::string> theirs;
    for (auto& [n, e] : manifest) theirs.insert(n);
    if (!first.empty())
        for (auto& [n, e] : read_manifest(first)) manifest.try_emplace(n, e);
    auto note_down = [&](const std::string& name, const std::string& path) {
        if (first.empty() || manifest.contains(name) || !ctx_.root) return;
        auto d = digest_file(path, BLAKE2B | SHA512);
        if (!d) return;
        make_dirs(dir_name(first));
        append_file(first, "DIST " + name + " " + std::to_string(d->size) + " BLAKE2B " + d->blake2b + " SHA512 " + d->sha512 + "\n");
        j.say(" * " + name + " has no checksum in the repository; what it is now is kept in " + first);
    };
    // The package directory itself has to match too, where the repository says so.
    if (j.has("strict") && !j.has("digest") && j.pkg.repo >= 0) {
        auto& repo = j.cfg.repos[j.pkg.repo];
        if (repo.layout_value("thin-manifests") != "true" && repo.layout_value("use-manifests", "strict") != "false") {
            std::string name = base_name(j.ebuild);
            auto it = manifest.find("EBUILD " + name);
            std::string why = it == manifest.end() ? "not in the Manifest" : check_file(j.ebuild, it->second);
            for (auto& [k, e] : manifest)
                if (why.empty() && e.type == "AUX")
                    if (auto w = check_file(dir + "/files/" + k.substr(4), e); !w.empty()) why = w, name = k.substr(4);
            if (!why.empty()) {
                j.say(" * " + j.pkg.cpv() + ": " + name + ": " + why);
                return false;
            }
        }
    }
    bool ok = true;
    std::vector<std::string> blocked;
    struct DownloadEnd {
        ~DownloadEnd() { Screen::download_end(); }
    } end_download;
    if (!check_only) {
        size_t need_files = 0;
        uint64_t need_bytes = 0;
        bool all_sized = true;
        std::set<std::string> seen;
        for (auto& f : j.sources) {
            if (!seen.insert(f.name).second) continue;
            auto it = manifest.find(f.name);
            const ManifestEntry* e = it == manifest.end() ? nullptr : &it->second;
            if (!find(f.name, e).empty()) continue;
            ++need_files;
            if (e && e->size) need_bytes += e->size;
            else all_sized = false;
        }
        if (need_files) Screen::download_start(need_files, all_sized ? need_bytes : 0);
    }
    for (auto& f : j.sources) {
        auto it = manifest.find(f.name);
        const ManifestEntry* e = it == manifest.end() ? nullptr : &it->second;
        if (!e && !j.has("digest") && (j.pkg.repo < 0 || j.cfg.repos[j.pkg.repo].layout_value("use-manifests", "strict") != "false")) {
            j.say(" * " + f.name + " is not in the Manifest of " + std::string(j.pkg.cp));
            ok = false;
            continue;
        }
        if (std::string have = find(f.name, e); !have.empty()) {
            std::string why = e ? check_file(have, *e) : "";
            if (why.empty()) {
                note_down(f.name, have);
                continue;
            }
            j.say(" * " + f.name + ": " + why);
            if (check_only || !have.starts_with(ctx_.distdir() + "/")) {
                ok = false;
                continue;
            }
            rename(have.c_str(), (have + "._checksum_failure_").c_str());
        } else if (check_only) {
            j.say(" * " + f.name + " is missing");
            ok = false;
            continue;
        }
        auto list = urls(j, f);
        if (list.empty()) {
            blocked.push_back(f.name);
            continue;
        }
        make_dirs(ctx_.distdir());
        std::string to = ctx_.distdir() + "/" + f.name, part = to + ".__download__";
        Lock lock(ctx_.distdir() + "/." + f.name + ".portage_lockfile", f.name);
        if (!find(f.name, e).empty()) { // someone else got it while we waited
            Screen::download_done(e ? e->size : 0);
            continue;
        }
        std::string log = ctx_.quiet ? j.log : "";
        bool got = false;
        for (auto& u : list) {
            if (interrupted()) return false;
            if (u.starts_with("/")) {
                if (!exists(u)) continue;
                struct stat st;
                stat(u.c_str(), &st);
                st.st_uid = geteuid(), st.st_gid = getegid(), st.st_mode = S_IFREG | 0664;
                clone_file(real_path(u), part, st);
            } else {
                struct stat st;
                uint64_t have = stat(part.c_str(), &st) ? 0 : st.st_size;
                bool resume = e && have > 0 && have < e->size;
                if (!resume) unlink(part.c_str());
                j.say(">>> Downloading '" + u + "'");
                Screen::download(part, e ? e->size : 0);
                bool good = download(u, part, log, resume);
                Screen::download("", 0);
                if (!good && (!e || !exists(part))) continue; // without a checksum only the exit status tells
                if (!e && (stat(part.c_str(), &st) || !st.st_size)) continue;
                if (!e && is_web_page(part) && !f.name.ends_with(".html") && !f.name.ends_with(".xml") && !f.name.ends_with(".svg")) {
                    j.say("!!! this address sent a web page instead of " + f.name);
                    unlink(part.c_str());
                    continue;
                }
            }
            std::string why = e ? check_file(part, *e) : "";
            if (why.empty()) {
                got = true;
                break;
            }
            j.say("!!! " + f.name + " from this address: " + why + (theirs.contains(f.name) ? "" : "; it was another file the first time, see " + first));
            struct stat st;
            if (!stat(part.c_str(), &st) && uint64_t(st.st_size) >= e->size) unlink(part.c_str()); // no use in continuing it
        }
        if (!got) {
            j.say(" * could not download " + f.name);
            ok = false;
            continue;
        }
        chmod(part.c_str(), 0664);
        if (ctx_.root && ctx_.uid && chown(part.c_str(), ctx_.uid, ctx_.gid)) {}
        if (rename(part.c_str(), to.c_str())) fail_errno("cannot keep " + to);
        uint64_t got_bytes = e ? e->size : 0;
        if (!got_bytes) {
            struct stat st;
            if (!stat(to.c_str(), &st)) got_bytes = uint64_t(st.st_size);
        }
        Screen::download_done(got_bytes);
        note_down(f.name, to);
        unlink((ctx_.distdir() + "/." + f.name + ".portage_lockfile").c_str());
    }
    if (!blocked.empty()) {
        j.a = join(blocked);
        j.phase("nofetch");
        return false;
    }
    return ok;
}

bool Fetcher::write_manifest(Job& j, std::string& why) {
    std::string dir = dir_name(j.ebuild), file = dir + "/Manifest";
    auto& repo = j.cfg.repos[j.pkg.repo];
    bool thin = repo.layout_value("thin-manifests") == "true";
    std::vector<std::string> hashes;
    each_word(repo.layout_value("manifest-hashes", "BLAKE2B SHA512"), [&](sv w) { hashes.emplace_back(w); });
    auto old = read_manifest(file);
    Fetcher f(j.ctx);
    std::map<std::pair<std::string, std::string>, std::string> lines; // sorted as Portage sorts them
    auto add = [&](const std::string& type, const std::string& name, const std::string& path) {
        auto d = digest_file(path, BLAKE2B | SHA512 | SHA256);
        if (!d) return why = "cannot read " + path, false;
        std::string l = type + " " + name + " " + std::to_string(d->size);
        for (auto& h : hashes) l += " " + h + " " + (h == "BLAKE2B" ? d->blake2b : h == "SHA512" ? d->sha512 : d->sha256);
        lines[{type, name}] = l;
        return true;
    };
    std::set<std::string> wanted;
    for (auto& s : source_files(j, j.pkg.meta("SRC_URI"), true)) wanted.insert(s.name);
    for (auto& [n, e] : old) // files of the other versions stay as they are
        if (e.type == "DIST" && !wanted.contains(n)) {
            std::string l = "DIST " + n + " " + std::to_string(e.size);
            for (auto& [h, v] : e.sums) l += " " + h + " " + v;
            lines[{"DIST", n}] = l;
        }
    for (auto& n : wanted) {
        std::string at = f.find(n, nullptr);
        if (at.empty()) return why = n + " is not in " + j.ctx.distdir(), false;
        if (!add("DIST", n, at)) return false;
    }
    if (!thin) {
        for (auto& n : list_dir(dir))
            if (n.ends_with(".ebuild") && !add("EBUILD", n, dir + "/" + n)) return false;
            else if (!n.ends_with(".ebuild") && n != "Manifest" && !is_dir(dir + "/" + n) && !add("MISC", n, dir + "/" + n)) return false;
        bool ok = true;
        walk_tree(dir + "/files", [&](const std::string& p, const struct stat& st) {
            if (S_ISREG(st.st_mode)) ok = ok && add("AUX", p.substr(1), dir + "/files" + p);
        });
        if (!ok) return false;
    }
    std::string text;
    for (auto& [k, l] : lines) text += l + "\n";
    if (text.empty()) unlink(file.c_str());
    else write_file(file, text, 0644);
    return true;
}
} // namespace rp
