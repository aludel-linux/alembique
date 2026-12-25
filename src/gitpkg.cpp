// "alm git URL": an ebuild for a program that only has a git repository. It looks at the source to see how it is
// built, writes the ebuild into the overlay "local", and from then on it is a package like every other.
#include "gitpkg.hpp"

#include "aur.hpp"
#include "commands.hpp"
#include "merge.hpp"
#include "resolver.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstring>
#include <set>
#include <unistd.h>

namespace rp {
namespace {
using Strings = std::vector<std::string>;
const char* git_usage = R"(alm git URL [options]       write an ebuild for a git repository into the overlay "local"
  -n, --name [CAT/]NAME    what to call it (default: app-misc/ and the end of the URL)
  -b, --branch BRANCH      follow this branch instead of the default one
  -t, --tag TAG            a fixed version; its number comes from the tag
  -d, --subdir DIR         the source is in a directory of the repository
  -i, --install            build and install it right away
      --repo NAME          another overlay
  -f, --force              write it even if it is there
alm git --update [-p]       rebuild every installed package from git whose repository has moved on (-p: only list them)
)";

bool has_text(const std::string& t, sv s) { return t.find(s) != std::string::npos; }
bool good_word(sv n) {
    return !n.empty() && (std::isalnum((unsigned char)n[0]) || n[0] == '_') &&
           std::all_of(n.begin(), n.end(), [](char c) { return std::isalnum((unsigned char)c) || sv("_+-").find(c) != sv::npos; });
}
bool good_ref(sv n) {
    return !n.empty() && n[0] != '-' && std::all_of(n.begin(), n.end(), [](char c) { return std::isalnum((unsigned char)c) || sv("._+-/@").find(c) != sv::npos; });
}
// Only what may stand between double quotes in an ebuild without a second thought.
bool good_url(sv u) {
    bool known = false;
    for (sv p : {"https://", "http://", "git://", "ssh://", "file://"}) known |= u.starts_with(p);
    return known && std::all_of(u.begin(), u.end(), [](char c) { return std::isalnum((unsigned char)c) || sv(":/._~+-@%=&?,").find(c) != sv::npos; });
}
std::string plain(const std::string& path) { // the source is a stranger's: never through a link, and not without end
    struct stat st;
    if (lstat(path.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_size > 4 << 20) return "";
    return read_file(path).value_or("");
}
std::string quoted(std::string s) {
    std::string r;
    for (char c : s)
        if (c == '\n' || c == '\t') r += ' ';
        else if ((unsigned char)c < 32) continue;
        else if (sv("\"\\$`").find(c) != sv::npos) r += '\\', r += c;
        else r += c;
    return r;
}
std::string find_license(const std::string& dir) {
    for (auto& f : list_dir(dir)) {
        std::string up;
        for (char c : f) up += char(std::toupper((unsigned char)c));
        if (!up.starts_with("LICENSE") && !up.starts_with("LICENCE") && !up.starts_with("COPYING") && !up.starts_with("UNLICENSE")) continue;
        std::string t = squeeze(plain(dir + "/" + f));
        if (has_text(t, "GNU AFFERO GENERAL PUBLIC LICENSE")) return "AGPL-3";
        bool v3 = has_text(t, "Version 3, 29 June 2007");
        if (has_text(t, "GNU LESSER GENERAL PUBLIC LICENSE")) return v3 ? "LGPL-3" : "LGPL-2.1";
        if (has_text(t, "GNU GENERAL PUBLIC LICENSE")) return v3 ? "GPL-3" : "GPL-2";
        if (has_text(t, "Apache License") && has_text(t, "Version 2.0")) return "Apache-2.0";
        if (has_text(t, "Mozilla Public License") && has_text(t, "2.0")) return "MPL-2.0";
        if (has_text(t, "Permission is hereby granted, free of charge")) return "MIT";
        if (has_text(t, "Permission to use, copy, modify, and") && has_text(t, "distribute this software for any purpose")) return "ISC";
        if (has_text(t, "Redistribution and use in source and binary forms")) return has_text(t, "Neither the name") ? "BSD" : "BSD-2";
        if (has_text(t, "This is free and unencumbered software")) return "Unlicense";
        if (has_text(t, "Boost Software License")) return "Boost-1.0";
        if (has_text(t, "This software is provided 'as-is'")) return "ZLIB";
    }
    return "";
}
// Names of pkg-config modules in calls like dependency('glib-2.0') or pkg_check_modules(X REQUIRED glib-2.0>=2.50).
void collect_modules(const std::string& t, const std::string& system, std::set<std::string>& into) {
    auto word_end = [&](size_t i) {
        while (i < t.size() && (std::isalnum((unsigned char)t[i]) || sv("._+-").find(t[i]) != sv::npos)) ++i;
        return i;
    };
    auto take = [&](std::string w) {
        if (size_t p = w.find_first_of("<>="); p != std::string::npos) w.resize(p);
        if (!w.empty() && std::isalpha((unsigned char)w[0])) into.insert(w);
    };
    if (system == "meson") {
        for (size_t p = 0; (p = t.find("dependency(", p)) != std::string::npos;) {
            bool declares = p >= 8 && t.compare(p - 8, 8, "declare_") == 0;
            p = t.find_first_not_of(" \t\n", p + 11);
            if (p == std::string::npos) break;
            if (declares || (t[p] != '\'' && t[p] != '"')) continue;
            size_t e = word_end(p + 1);
            take(t.substr(p + 1, e - p - 1));
        }
        return;
    }
    for (sv call : {sv("pkg_check_modules"), sv("pkg_search_module"), sv("PKG_CHECK_MODULES")})
        for (size_t p = 0; (p = t.find(call, p)) != std::string::npos;) {
            p += call.size();
            size_t b = t.find_first_not_of(" \t", p), e = b == std::string::npos ? b : t.find(')', b);
            if (e == std::string::npos || t[b] != '(') continue;
            std::string in = t.substr(b + 1, e - b - 1);
            bool ac = call[0] == 'P';
            if (ac) { // PKG_CHECK_MODULES(NAME, [mod1 >= 1 mod2], ...)
                size_t c = in.find(',');
                if (c == std::string::npos) continue;
                in = in.substr(c + 1);
                in = in.substr(0, in.find(','));
                std::erase_if(in, [](char x) { return x == '[' || x == ']' || x == '"'; });
            }
            std::erase(in, '"');
            auto w = words(in);
            for (size_t i = ac ? 0 : 1; i < w.size(); ++i) {
                static const std::set<sv> no{"REQUIRED", "QUIET", "IMPORTED_TARGET", "GLOBAL", "NO_CMAKE_PATH", "NO_CMAKE_ENVIRONMENT_PATH"};
                if (sv(">=<!").find(w[i][0]) != sv::npos) {
                    if (w[i].find_first_not_of("<>=!") == sv::npos) ++i; // the version after it
                    continue;
                }
                if (no.contains(w[i]) || w[i].find('$') != sv::npos) continue;
                take(std::string(w[i]));
            }
        }
}
std::string toml_value(const std::string& t, sv section, sv key) {
    std::string r;
    bool in = false;
    each_line(t, [&](sv l) {
        l = trim(l);
        if (l.starts_with("[")) in = l == "[" + std::string(section) + "]";
        if (!in || !r.empty() || !l.starts_with(key)) return;
        sv v = trim(l.substr(key.size()));
        if (!v.starts_with("=")) return;
        v = trim(v.substr(1));
        if (v.size() > 1 && (v[0] == '"' || v[0] == '\'')) r = v.substr(1, v.find(v[0], 1) - 1);
    });
    return r;
}
int run_git(const Strings& args, const std::string& dir = {}) {
    Spawn s;
    s.argv = {"git", "-c", "core.symlinks=false", "-c", "protocol.ext.allow=never", "-c", "advice.detachedHead=false"};
    if (!dir.empty()) s.argv.insert(s.argv.end(), {"-C", dir});
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    return run(s);
}

struct Wish {
    std::string url, name, branch, tag, subdir, repo = "local";
    bool force = false, install = false;
};

int make_package(Wish w) {
    Config cfg("");
    if (is_dir(w.url)) w.url = "file://" + real_path(w.url);
    if (!good_url(w.url)) fail(w.url + " is no address this program takes (https, ssh, git, or a directory)");
    std::string cat = "app-misc", pn = w.name;
    if (size_t s = pn.find('/'); s != std::string::npos) cat = pn.substr(0, s), pn = pn.substr(s + 1);
    if (pn.empty()) {
        std::string u = w.url;
        while (u.ends_with("/")) u.pop_back();
        pn = base_name(u);
        if (pn.ends_with(".git")) pn.resize(pn.size() - 4);
        for (char& c : pn)
            if (c == '.') c = '-';
        if (size_t d = pn.rfind('-'); d != std::string::npos && valid_version(sv(pn).substr(d + 1))) pn[d] = '_'; // "foo-2" would be a version
    }
    if (!good_word(pn) || !good_word(cat)) fail(cat + "/" + pn + " is no name for a package; choose one with --name");
    if (!w.branch.empty() && !w.tag.empty()) fail("either a branch or a tag");
    for (auto* r : {&w.branch, &w.tag, &w.subdir})
        if (!r->empty() && !good_ref(*r)) fail(*r + " cannot be used here");
    if (has_text(w.subdir, "..")) fail("the directory has to be inside the repository");
    std::string ver = w.tag.empty() ? "9999" : tag_version(w.tag);
    if (ver.empty()) fail("there is no version number in the tag " + w.tag);

    // ---- the source, only to look at
    const char* tmp = getenv("TMPDIR");
    std::string dir = std::string(tmp && *tmp ? tmp : "/var/tmp") + "/alm-git-XXXXXX";
    if (!mkdtemp(dir.data())) fail_errno("cannot make " + dir);
    struct Gone {
        std::string d;
        ~Gone() { remove_tree(d); }
    } gone{dir};
    Strings clone{"clone", "--quiet", "--depth", "1"};
    if (auto& r = w.tag.empty() ? w.branch : w.tag; !r.empty()) clone.insert(clone.end(), {"--branch", r});
    clone.insert(clone.end(), {"--", w.url, dir + "/src"});
    if (run_git(clone)) fail("cannot fetch " + w.url);
    std::string src = dir + "/src" + (w.subdir.empty() ? "" : "/" + w.subdir);
    if (!is_dir(src)) fail("the repository has no directory " + w.subdir);
    SourceTree st = look_at_source(src);
    if (st.system == "cargo" && !w.tag.empty()) ver += ".9999"; // cargo.eclass only downloads crates for such versions
    if (st.license.empty() && !w.subdir.empty()) st.license = find_license(dir + "/src");
    if (st.system.empty()) fail("no build system this program knows (CMake, Meson, autotools, Cargo, Go, Python, make) in " + w.url);

    // ---- whom the modules belong to
    Context ctx(cfg);
    Installed inst(cfg);
    Merger merger(ctx, inst);
    std::set<std::string> deps;
    Strings review = st.notes;
    for (auto& m : st.modules) {
        std::string cp;
        for (auto& d : {"/usr/" + cfg.get("LIBDIR_" + cfg.get("DEFAULT_ABI"), "lib"), std::string("/usr/lib"), std::string("/usr/share")}) {
            std::string f = d + "/pkgconfig/" + m + ".pc";
            if (!exists(f)) continue;
            auto who = merger.owners({f});
            if (!who.empty()) cp = who[0].first->cp;
            break;
        }
        if (cp.empty()) review.push_back("it asks pkg-config for " + m + ", which nothing installed here has: add the package to DEPEND if it is needed");
        else deps.insert(cp);
    }

    // ---- the ebuild
    static const std::map<std::string, Strings> eclasses{{"cmake", {"cmake"}}, {"meson", {"meson"}}, {"autotools", {"autotools"}}, {"configure", {}},
                                                         {"cargo", {"cargo"}}, {"go", {"go-module"}}, {"python", {"distutils-r1"}}, {"make", {"toolchain-funcs"}}};
    Strings inherit = eclasses.at(st.system);
    inherit.push_back("git-r3");
    std::string e = "# Written by \"alm git\" from " + w.url + ".\n\nEAPI=8\n\n", fns;
    if (st.system == "python") e += "DISTUTILS_USE_PEP517=" + st.backend + "\nPYTHON_COMPAT=( " + python_versions(cfg) + " )\n\n";
    e += "inherit " + join(inherit) + "\n\n";
    std::string home = w.url;
    if (home.ends_with(".git")) home.resize(home.size() - 4);
    if (!home.starts_with("http")) home = "https://wiki.gentoo.org/wiki/No_homepage";
    e += "DESCRIPTION=\"" + quoted(st.description.empty() ? pn + ", from its git repository" : st.description.substr(0, 78)) + "\"\nHOMEPAGE=\"" + home + "\"\n";
    e += "EGIT_REPO_URI=\"" + w.url + "\"\n";
    if (!w.branch.empty()) e += "EGIT_BRANCH=\"" + w.branch + "\"\n";
    if (!w.tag.empty()) e += "EGIT_COMMIT=\"" + w.tag + "\"\n";
    if (!w.subdir.empty()) e += "S=\"${WORKDIR}/${P}/" + w.subdir + "\"\n";
    if (st.license.empty()) review.push_back("no licence was recognised; find out what it says");
    e += "\nLICENSE=\"" + (st.license.empty() ? "all-rights-reserved" : st.license) + "\"\nSLOT=\"0\"\n";
    if (!w.tag.empty()) e += "KEYWORDS=\"~" + cfg.arch + "\"\n";
    if (st.license.empty()) e += "RESTRICT=\"bindist mirror\"\n";
    if (!deps.empty()) {
        e += "\nRDEPEND=\"";
        for (auto& d : deps) e += "\n\t" + d;
        e += "\n\"\nDEPEND=\"${RDEPEND}\"\n";
    }
    if (!st.modules.empty()) e += "BDEPEND=\"virtual/pkgconfig\"\n";
    if (st.system == "autotools") fns = "src_prepare() {\n\tdefault\n\teautoreconf\n}\n";
    if (st.system == "cargo") fns = "src_unpack() {\n\tgit-r3_src_unpack\n\tcd \"${S}\" || die\n\tcargo_live_src_unpack\n}\n";
    if (st.system == "go") {
        bool root = false;
        for (auto& f : list_dir(src)) root |= f.ends_with(".go") && has_text(plain(src + "/" + f), "package main");
        fns = "src_unpack() {\n\tgit-r3_src_unpack\n" + std::string(is_dir(src + "/vendor") ? "" : "\tgo-module_live_vendor\n") + "}\n\nsrc_compile() {\n\tmkdir \"${T}/bin\" || die\n\tego build -o \"${T}/bin/\" " +
              std::string(root ? "." : "./cmd/...") + "\n}\n\nsrc_install() {\n\tdobin \"${T}\"/bin/*\n\teinstalldocs\n}\n";
    }
    if (st.system == "make") {
        std::string mk;
        for (const char* f : {"GNUmakefile", "Makefile", "makefile"})
            if (mk.empty()) mk = plain(src + "/" + f);
        fns = "src_compile() {\n\temake CC=\"$(tc-getCC)\" CXX=\"$(tc-getCXX)\" PREFIX=\"${EPREFIX}/usr\"\n}\n\nsrc_install() {\n";
        if (!has_text(mk, "\ninstall")) {
            fns += "\tdobin " + pn + "\n\teinstalldocs\n";
            review.push_back("its Makefile installs nothing: src_install() guesses that the program is called " + pn);
        } else if (has_text(mk, "DESTDIR")) fns += "\temake DESTDIR=\"${D}\" PREFIX=\"${EPREFIX}/usr\" install\n\teinstalldocs\n";
        else {
            fns += "\temake PREFIX=\"${ED}/usr\" install\n\teinstalldocs\n";
            review.push_back("its Makefile does not know DESTDIR: see in src_install() where it puts things");
        }
        fns += "}\n";
    }
    for (auto& r : review) e += "# REVIEW: " + r + "\n";
    if (!fns.empty()) e += "\n" + fns;

    std::string at = local_repository(cfg, w.repo, w.force) + "/" + cat + "/" + pn, file = at + "/" + pn + "-" + ver + ".ebuild";
    if (exists(file) && !w.force) fail(file + " is there already; --force writes it again");
    make_dirs(at);
    write_file(file, e, 0644);
    Config now(""); // only repositories with whole Manifests want one for this
    if (int k = now.repo_index(w.repo); k >= 0) {
        if (now.repos[k].layout_value("thin-manifests") != "true" && now.repos[k].layout_value("use-manifests", "strict") != "false") ebuild_command({file, "manifest"});
    }
    std::printf("%s (%s)\n", file.c_str(), st.system.c_str());
    for (auto& r : review) std::printf(" * %s\n", r.c_str());
    std::fflush(stdout);
    std::string atom = "=" + cat + "/" + pn + "-" + ver, words_kw = w.tag.empty() ? "**" : "~" + cfg.arch, kw = "/etc/portage/package.accept_keywords";
    if (!w.install) {
        std::printf("\nNothing was installed yet. To do it:\n  echo '%s %s' >> %s%s\n  alm --ask %s::%s\n", atom.c_str(), words_kw.c_str(), kw.c_str(), is_dir(kw) ? "/alm-git" : "", atom.c_str(), w.repo.c_str());
        return 0;
    }
    make_dirs("/etc/portage");
    if (!exists(kw)) make_dirs(kw);
    std::string f = is_dir(kw) ? kw + "/alm-git" : kw, line = atom + " " + words_kw;
    if (auto t = read_file(f).value_or(""); !has_text("\n" + t, "\n" + line + "\n")) {
        append_file(f, (t.empty() || t.ends_with("\n") ? "" : "\n") + line + "\n");
        std::printf("%s: %s\n", f.c_str(), line.c_str());
        std::fflush(stdout);
    }
    return emerge_command({atom + "::" + w.repo}, false);
}

// The text of a variable in a saved environment.
std::string saved(const std::string& env, const std::string& name) {
    size_t p = env.find(" " + name + "=\"");
    if (p == std::string::npos) return "";
    p += name.size() + 3;
    return env.substr(p, env.find('"', p) - p);
}
int update_all(bool pretend) {
    Config cfg("");
    Installed inst(cfg);
    Strings again;
    int asked = 0, failed = 0;
    for (Pkg* p : inst.all) {
        std::string in = " " + read_file(p->dir + "INHERITED").value_or("") + " ";
        std::replace(in.begin(), in.end(), '\n', ' ');
        bool exh = has_text(in, " scm-git ");
        if (!has_text(in, " git-r3 ") && !exh) continue;
        Spawn b;
        b.argv = {"bzip2", "-dc", p->dir + "environment.bz2"};
        std::string env = capture(b).out;
        std::string url = saved(env, exh ? "SCM_REPOSITORY" : "EGIT_REPO_URI"), have = saved(env, exh ? "SCM_ACTUAL_REVISION" : "EGIT_VERSION");
        std::string branch = saved(env, exh ? "SCM_BRANCH" : "EGIT_BRANCH"), fixed = saved(env, exh ? "SCM_TAG" : "EGIT_COMMIT");
        url = url.substr(0, url.find_first_of(" \t\n"));
        if (have.empty() || url.empty() || (!fixed.empty() && fixed != have)) continue; // a tag does not move
        if (!good_url(url) || (!branch.empty() && !good_ref(branch))) continue;
        ++asked;
        Spawn g;
        g.argv = {"git", "-c", "protocol.ext.allow=never", "ls-remote", "--", url, branch.empty() ? "HEAD" : "refs/heads/" + branch};
        auto r = capture(g);
        auto w = words(r.out);
        if (r.status || w.empty()) {
            std::printf("%-40s %s does not answer\n", p->cpv().c_str(), url.c_str());
            ++failed;
        } else if (w[0] != have) {
            std::printf("%-40s %.12s -> %.12s\n", p->cpv().c_str(), have.c_str(), std::string(w[0]).c_str());
            again.push_back("=" + p->cpv());
        }
    }
    std::printf("%d packages from git, %zu with something new\n", asked, again.size());
    std::fflush(stdout);
    if (pretend || again.empty()) return failed ? 1 : 0;
    again.insert(again.begin(), "--oneshot");
    int r = emerge_command(again, false);
    return r ? r : failed ? 1 : 0;
}
} // namespace

std::string tag_version(sv tag) {
    size_t p = tag.find_first_of("0123456789");
    if (p == sv::npos) return "";
    std::string v(tag.substr(p));
    for (char& c : v)
        if (c == '_') c = '.';
    for (sv s : {"alpha", "beta", "pre", "rc"})
        if (size_t q = v.find(s); q != std::string::npos && q) {
            if (v[q - 1] == '-' || v[q - 1] == '.') v[q - 1] = '_';
            else v.insert(q, "_"), ++q;
            if (q + s.size() < v.size() && (v[q + s.size()] == '.' || v[q + s.size()] == '-')) v.erase(q + s.size(), 1);
            break;
        }
    return valid_version(v) ? v : "";
}

SourceTree look_at_source(const std::string& dir) {
    SourceTree s;
    auto there = [&](const char* f) {
        struct stat st;
        return !lstat((dir + "/" + f).c_str(), &st) && S_ISREG(st.st_mode);
    };
    std::string py = plain(dir + "/pyproject.toml");
    if (there("meson.build")) s.system = "meson";
    else if (there("CMakeLists.txt")) s.system = "cmake";
    else if (there("configure.ac") || there("configure.in")) s.system = "autotools";
    else if (there("configure")) s.system = "configure";
    else if (there("Cargo.toml")) s.system = "cargo";
    else if (there("go.mod")) s.system = "go";
    else if (has_text(py, "[build-system]") || has_text(py, "[project]") || there("setup.py")) s.system = "python";
    else if (there("Makefile") || there("GNUmakefile") || there("makefile")) s.system = "make";
    // A few have a Python or Rust package with a build system of another kind beside it; those first ones win.
    if (s.system == "python") {
        s.backend = "setuptools";
        for (auto [text, name] : {std::pair{"hatchling", "hatchling"}, {"flit_core", "flit"}, {"poetry", "poetry"}, {"pdm", "pdm-backend"}, {"maturin", "maturin"},
                                  {"scikit_build_core", "scikit-build-core"}, {"mesonpy", "meson-python"}, {"uv_build", "uv-build"}}) {
            size_t b = py.find("build-backend");
            if (b != std::string::npos && has_text(py.substr(b, py.find('\n', b) - b), text)) {
                s.backend = name;
                break;
            }
        }
        s.description = toml_value(py, "project", "description");
        s.notes.push_back("what it needs while running is in its pyproject.toml or setup.py; write that into RDEPEND");
    }
    if (s.system == "cargo") {
        std::string t = plain(dir + "/Cargo.toml");
        s.description = toml_value(t, "package", "description");
        if (!has_text(t, "[package]")) s.notes.push_back("this is a workspace: src_install() may need cargo_src_install --path DIR");
    }
    std::set<std::string> mods;
    const char* file = s.system == "meson" ? "meson.build" : s.system == "cmake" ? "CMakeLists.txt" : s.system == "autotools" ? "configure.ac" : nullptr;
    if (file) {
        collect_modules(plain(dir + "/" + file), s.system, mods);
        for (auto& d : list_dir(dir)) // and the directories below, where the work is often done
            if (struct stat st; !lstat((dir + "/" + d).c_str(), &st) && S_ISDIR(st.st_mode)) collect_modules(plain(dir + "/" + d + "/" + file), s.system, mods);
    }
    if (s.system == "meson")
        for (const char* m : {"threads", "dl", "m", "appleframeworks", "openmp", "python3", "intl", "boost"}) mods.erase(m);
    s.modules.assign(mods.begin(), mods.end());
    s.license = find_license(dir);
    return s;
}

int git_command(const std::vector<std::string>& a) {
    Wish w;
    bool update = false, pretend = false;
    for (size_t i = 0; i < a.size(); ++i) {
        auto& x = a[i];
        auto value = [&] {
            if (i + 1 >= a.size()) fail(x + " needs a value");
            return a[++i];
        };
        if (x == "-h" || x == "--help") return std::fputs(git_usage, stdout), 0;
        else if (x == "-n" || x == "--name") w.name = value();
        else if (x == "-b" || x == "--branch") w.branch = value();
        else if (x == "-t" || x == "--tag") w.tag = value();
        else if (x == "-d" || x == "--subdir") w.subdir = value();
        else if (x == "--repo") w.repo = value();
        else if (x == "-i" || x == "--install") w.install = true;
        else if (x == "-f" || x == "--force") w.force = true;
        else if (x == "-u" || x == "--update") update = true;
        else if (x == "-p" || x == "--pretend") pretend = true;
        else if (x.starts_with("-")) return std::fprintf(stderr, "alm git: %s is not understood\n", x.c_str()), 2;
        else if (w.url.empty()) w.url = x;
        else fail("one repository at a time");
    }
    if (update) return update_all(pretend);
    if (w.url.empty()) return std::fputs(git_usage, stderr), 2;
    if (!good_word(w.repo)) fail("that is no name for a repository: " + w.repo);
    return make_package(w);
}
} // namespace rp
