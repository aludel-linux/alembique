// Newer patches than the known ones, looked for where their authors publish them (track=yes). GitHub's API refuses
// after a few questions, so this asks with git and fetches only lists: no file but the patch itself comes down.
#include "aur.hpp"
#include "commands.hpp"
#include "kernels.hpp"
#include "sys.hpp"
#include "version.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <unistd.h>

namespace rp::kernel {
namespace {
std::string place(const char* env, const char* usual) { // another one for a mirror, and for the tests
    const char* e = getenv(env);
    return e && *e ? e : usual;
}
std::string github() { return place("ALM_GITHUB", "https://github.com"); }
std::string raw() { return place("ALM_GITHUB_RAW", "https://raw.githubusercontent.com"); }
bool hex(sv s) { return s.size() >= 40 && s.size() <= 64 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c); }); }
bool plain(sv s) { return s.find("..") == sv::npos && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalnum(c) || std::strchr("._/-+", c); }); }
Captured git(std::vector<std::string> args) {
    Spawn s;
    s.argv = {"env", "GIT_TERMINAL_PROMPT=0", "GIT_CONFIG_NOSYSTEM=1", "GIT_CONFIG_GLOBAL=/dev/null", "LC_ALL=C", "git", "-c", "core.hooksPath=/dev/null", "-c", "http.lowSpeedLimit=500", "-c", "http.lowSpeedTime=20"};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    return capture(s);
}
struct Shelf { // lists that were fetched, gone at the end
    std::string dir;
    std::map<std::string, std::string> heads; // repository -> commit, empty when it could not be reached
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> files; // repository -> path, id
    ~Shelf() {
        if (!dir.empty()) remove_tree(dir);
    }
    const std::string& top() {
        if (dir.empty()) {
            char t[] = "/tmp/alm-track.XXXXXX";
            if (!mkdtemp(t)) fail_errno("a temporary directory");
            dir = t;
        }
        return dir;
    }
    const std::string& list(const std::string& repo) {
        if (auto it = heads.find(repo); it != heads.end()) return it->second;
        std::string d = top() + "/" + std::to_string(heads.size());
        auto& head = heads[repo];
        if (git({"clone", "-q", "--depth", "1", "--filter=blob:none", "--no-checkout", github() + "/" + repo, d}).status) return head;
        auto h = git({"-C", d, "rev-parse", "HEAD"}), l = git({"-C", d, "ls-tree", "-r", "HEAD"});
        std::string sha(trim(h.out));
        if (h.status || l.status || !hex(sha)) return head;
        each_line(l.out, [&](sv x) { // mode blob id<TAB>path
            size_t tab = x.find('\t');
            auto w = words(x.substr(0, tab));
            if (tab != sv::npos && w.size() == 3 && w[1] == "blob" && hex(w[2]) && plain(x.substr(tab + 1))) files[repo].push_back({std::string(x.substr(tab + 1)), std::string(w[2])});
        });
        return head = sha;
    }
};
Shelf& shelf() {
    static Shelf s;
    return s;
}
// 7.4-rc7 before 7.4, 7.3.9 before 7.3.10
std::vector<long> order(sv v) {
    std::vector<long> r;
    for (size_t i = 0; i < v.size();) {
        if (std::isdigit(static_cast<unsigned char>(v[i]))) {
            long n = 0;
            for (; i < v.size() && std::isdigit(static_cast<unsigned char>(v[i])); ++i) n = std::min(n * 10 + (v[i] - '0'), 1000000000L);
            r.push_back(n);
        } else {
            if (v.substr(i).starts_with("rc")) r.push_back(-1), ++i;
            ++i;
        }
    }
    return r;
}
} // namespace

std::string best_bore(const std::vector<std::string>& paths, const std::string& series) {
    std::string best;
    std::pair<std::vector<long>, std::vector<long>> top;
    for (auto& p : paths) {
        const std::string start = "patches/stable/0001-linux" + series;
        size_t b = p.find("-bore-", start.size() > p.size() ? p.size() : start.size() - 1);
        if (!p.starts_with(start) || !p.ends_with(".patch") || b == std::string::npos || b < start.size()) continue;
        std::string rest = p.substr(start.size(), b - start.size());
        if (!rest.empty() && rest[0] != '.' && rest[0] != '-') continue; // 7.40 is not 7.4
        std::pair now{order(series + rest + (rest.find("rc") == std::string::npos ? ".0" : "")), order(sv(p).substr(b + 6, p.size() - b - 12))};
        if (best.empty() || now > top) best = p, top = now;
    }
    return best;
}
std::optional<Known> newest_patch(const std::string& name, const std::string& series, std::string& why, bool cachy) {
    if (!in_path("git")) return why = "git is needed to look for newer patches", std::nullopt;
    if (series.empty() || !plain(series)) return why = "no series", std::nullopt;
    auto& s = shelf();
    const std::string bore = "firelzrd/bore-scheduler", patches = "CachyOS/kernel-patches", linux = "CachyOS/linux";
    auto from = [&](const std::string& repo, const std::string& path) -> std::optional<Known> {
        for (auto& [p, id] : s.files[repo])
            if (p == path) return Known{name, series, "", raw() + "/" + repo + "/" + s.heads[repo] + "/" + p, "", "", id};
        return std::nullopt;
    };
    if (name == "bbr3") {
        auto r = git({"ls-remote", github() + "/" + linux, "refs/heads/" + series + "/bbr3"});
        if (r.status) return why = github() + "/" + linux + " cannot be reached", std::nullopt;
        std::string sha(trim(sv(r.out).substr(0, r.out.find('\t'))));
        if (!hex(sha)) return why = "nothing there for " + series, std::nullopt;
        // How many commits lie on top of the release they start from? Only the commits come, none of their files.
        std::string d = s.top() + "/linux";
        if (git({"init", "-q", d}).status || git({"-C", d, "fetch", "-q", "--depth", "40", "--filter=tree:0", github() + "/" + linux, sha}).status) return why = github() + "/" + linux + " cannot be reached", std::nullopt;
        size_t n = 0;
        bool base = false;
        each_line(git({"-C", d, "log", "--first-parent", "--format=%s", sha}).out, [&](sv l) {
            base = base || (l.starts_with("Linux ") && l.size() > 6 && std::isdigit(static_cast<unsigned char>(l[6])));
            n += !base;
        });
        if (!base || !n || n > 30) return why = "it cannot be told where the patch for " + series + " starts", std::nullopt;
        return Known{name, series, "", github() + "/" + linux + "/compare/" + sha + "~" + std::to_string(n) + "..." + sha + ".diff", "", "", sha};
    }
    if (name == "bore" && !cachy) {
        if (!s.list(bore).empty()) {
            std::vector<std::string> v;
            for (auto& [p, id] : s.files[bore]) v.push_back(p);
            if (auto p = best_bore(v, series); !p.empty()) return from(bore, p);
        } else why = github() + "/" + bore + " cannot be reached";
    }
    const char* path = name == "bore" ? (cachy ? "/sched/0001-bore-cachy.patch" : "/sched/0001-bore.patch") : name == "prjc" ? (cachy ? "/sched/0001-prjc-cachy.patch" : "/sched/0001-prjc.patch") : name == "poc" ? "/misc/poc-selector.patch" : name == "nap" ? "/misc/nap-governor.patch" : name == "reflex" ? "/misc/reflex-governor.patch" : nullptr;
    if (!path) return why = "nobody knows where to look for it", std::nullopt;
    if (s.list(patches).empty()) return why = github() + "/" + patches + " cannot be reached", std::nullopt;
    auto r = from(patches, series + path);
    if (!r && why.empty()) why = "nothing there for " + series;
    return r;
}

// ---- the sources of CachyOS -----------------------------------------------------------------------------
std::string cachyos_version(sv tag) {
    if (!tag.starts_with("cachyos-")) return {};
    std::string v(tag.substr(8));
    size_t dash = v.rfind('-');
    auto digits = [](sv x) { return !x.empty() && x.size() < 6 && std::all_of(x.begin(), x.end(), [](unsigned char c) { return std::isdigit(c); }); };
    if (dash == std::string::npos || !digits(sv(v).substr(dash + 1))) return {};
    std::string n = v.substr(dash + 1), up = v.substr(0, dash);
    if (size_t rc = up.find("-rc"); rc != std::string::npos) {
        if (!digits(sv(up).substr(rc + 3))) return {};
        up[rc] = '_';
    }
    size_t dots = 0;
    std::string part;
    for (char c : up.substr(0, up.find('_')) + ".") {
        if (c != '.') part += c;
        else if (!digits(part)) return {};
        else part.clear(), ++dots;
    }
    return dots < 2 || dots > 3 ? "" : up + "-r" + n;
}
std::string cachyos_tag(const std::vector<std::string>& tags, std::string wanted, bool testing) {
    // As they write it, 7.4.0-3 or 7.4-rc7-1, or as it is called here.
    if (auto v = cachyos_version("cachyos-" + wanted); !v.empty()) wanted = v;
    std::string best, top;
    for (auto& t : tags) {
        std::string v = cachyos_version(t);
        if (v.empty()) continue;
        bool fits = wanted.empty() || v == wanted || v.starts_with(wanted + "-r") || v.starts_with(wanted + ".") || (wanted.find("_rc") == std::string::npos && v.starts_with(wanted + "_rc"));
        if (!fits || (v.find("_rc") != std::string::npos && !testing && v != wanted && wanted.find("_rc") == std::string::npos)) continue;
        if (best.empty() || vercmp(v, top) > 0) best = t, top = v;
    }
    return best;
}
std::string cachyos_sources(const Config& c, const std::string& wanted, bool testing, bool ask) {
    if (!in_path("git")) fail("git is needed to see which versions CachyOS has");
    if (c.arch != "amd64") fail("the kernels of CachyOS are for amd64 only");
    const std::string repo = "/CachyOS/linux";
    auto l = git({"ls-remote", "--tags", "--refs", github() + repo, "refs/tags/cachyos-*"});
    if (l.status) fail(github() + repo + " cannot be reached");
    std::vector<std::string> tags;
    each_line(l.out, [&](sv x) {
        if (size_t p = x.find("refs/tags/"); p != sv::npos && plain(x.substr(p + 10))) tags.emplace_back(x.substr(p + 10));
    });
    std::string tag = cachyos_tag(tags, wanted, testing);
    if (tag.empty()) fail("CachyOS has no kernel " + (wanted.empty() ? std::string("that is finished; --testing takes others") : wanted + " (--testing looks at release candidates, too)"));
    std::string v = cachyos_version(tag), url = github() + repo + "/releases/download/" + tag + "/" + tag + ".tar.gz";
    int k = c.repo_index("local");
    if (k >= 0 && exists(c.repos[k].path + "/sys-kernel/cachyos-sources/cachyos-sources-" + v + ".ebuild")) return v;
    std::printf("cachyos-sources-%s: %s\nThe work of CachyOS, not of Gentoo; about 260 MiB. Its checksum is remembered when it comes; nobody has checked this first one.\n", v.c_str(), url.c_str());
    if (!agree("Download it?", ask)) return {};
    std::string at = local_repository(c, "local", false), dir = at + "/sys-kernel/cachyos-sources", file = dir + "/cachyos-sources-" + v + ".ebuild";
    make_dirs(dir);
    if (std::string f = at + "/profiles/categories"; !exists(f)) write_file(f, "sys-kernel\n", 0644);
    write_file(file, "# Written by alm kernel install cachyos\nEAPI=8\nETYPE=\"sources\"\nK_SECURITY_UNSUPPORTED=1\ninherit kernel-2\ndetect_version\n\nDESCRIPTION=\"The kernel sources of CachyOS\"\nHOMEPAGE=\"https://github.com/CachyOS/linux\"\nSRC_URI=\"" + url +
                         "\"\nKEYWORDS=\"" + (v.find("_rc") == std::string::npos ? "" : "~") + "amd64\"\nRESTRICT=\"mirror\"\n\nsrc_unpack() {\n\tunpack ${A}\n\tmv \"${WORKDIR}\"/" + tag + " \"${S}\" || die\n\tunpack_set_extraversion\n\tunpack_fix_install_path\n\tenv_setup_kernel_makeopts\n}\n", 0644);
    std::fflush(stdout);
    if (ebuild_command({file, "manifest"})) {
        unlink(file.c_str());
        fail("the sources of " + tag + " could not be fetched; nothing was changed");
    }
    return v;
}
} // namespace rp::kernel
