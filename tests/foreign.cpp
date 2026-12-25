#include "exheres.hpp"
#include "gitpkg.hpp"
#include "sys.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

using namespace rp;
static int failed = 0, ran = 0;
#define CHECK(x) (++ran, (x) ? void() : (void(++failed), void(std::printf("%s:%d: %s\n", __FILE__, __LINE__, #x))))
#define SAME(a, b) (++ran, (a) == (b) ? void() : (void(++failed), void(std::printf("%s:%d: %s\n  is %s\n", __FILE__, __LINE__, #a, std::string(a).c_str()))))

static std::string value(const std::string& text, const std::string& key) {
    std::string r;
    each_line(text, [&](sv l) {
        if (l.starts_with(key + "=")) r = squeeze(l.substr(key.size() + 1));
    });
    return r;
}
static std::string all(const std::vector<std::vector<std::string>>& v) {
    std::string r;
    for (auto& x : v) r += (r.empty() ? "" : " | ") + join(x);
    return r;
}

static void recipes() {
    using namespace exheres;
    SAME(version("scm"), "9999");
    SAME(version("1.2-scm"), "1.2.9999");
    SAME(version("1.0-beta2"), "1.0_beta2");
    SAME(version("7.2alpha6-r1"), "7.2_alpha6-r1");
    SAME(version("9.8p1"), "9.8_p1");
    SAME(version("1.2_pre3"), "1.2_pre3");
    SAME(version("9.0.0.5g"), "9.0.0.5g");
    SAME(flag("python_abis:3.13"), "python_targets_python3_13");
    SAME(flag("python_abis:3.13", true), "python_single_target_python3_13");
    SAME(flag("linguas:pt_BR"), "l10n_pt-BR");
    auto o = origin("/x/packages/dev-libs/foo-bar/foo-bar-1.2-r3.exheres-0");
    CHECK(o && o->category == "dev-libs" && o->pn == "foo-bar" && o->ver == "1.2-r3");
    CHECK(!origin("/x/packages/dev-libs/foo/foo.exlib"));

    Target t;
    t.chost = "x86_64-pc-linux-gnu", t.arch = "amd64";
    add_names(t, "# a comment\ndev-scm/git dev-vcs/git\nsys-libs/libgcc -\ndev-build/autoconf:2.5 dev-build/autoconf:2.69\n"
                 "dev-build/autoconf:2.7 dev-build/autoconf:\nmedia-libs/lcms2 media-libs/lcms:2\nlicence BSD-3 BSD\n");
    SAME(t.name("dev-scm/git"), "dev-vcs/git");
    SAME(t.name("sys-libs/libgcc"), "sys-libs/libgcc");
    SAME(t.name("user/ntp"), "acct-user/ntp");
    SAME(all(atoms("dev-libs/foo[>=1.2&<3]", t)), ">=dev-libs/foo-1.2 <dev-libs/foo-3");
    SAME(all(atoms("dev-libs/foo[=1.2|=1.3]", t)), "=dev-libs/foo-1.2 | =dev-libs/foo-1.3");
    SAME(all(atoms("dev-libs/foo:2[~>1.4.2]", t)), ">=dev-libs/foo-1.4.2:2 <dev-libs/foo-1.5:2");
    SAME(all(atoms("dev-build/autoconf:2.5", t)), "dev-build/autoconf:2.69");
    SAME(all(atoms("dev-build/autoconf:2.7", t)), "dev-build/autoconf");
    SAME(all(atoms("media-libs/lcms2", t)), "media-libs/lcms:2");
    CHECK(atoms("sys-libs/libgcc", t).empty());
    auto m = masks("( app-misc/screen[~scm] dev-scm/git[<2] ) [[ token = scm ]]\ndev-build/autoconf:2.5[<2.6] [[ author = [ A B <a@b.c> ] ]]\n", t);
    CHECK(m.size() == 3);
    SAME(join(m), "~app-misc/screen-9999 <dev-vcs/git-2 <dev-build/autoconf-2.6:2.5");
    bool thrown = false;
    try {
        parse("( a/b");
    } catch (const std::runtime_error&) { thrown = true; }
    CHECK(thrown);

    std::string x = translate({{"SUMMARY", "A thing"}, {"SLOT", "0"}, {"LICENCES", "|| ( BSD-3 MIT )"}, {"PLATFORMS", "~amd64 ~x86"},
                               {"MYOPTIONS", "ssl [[ description = [ x ] ]]"},
                               {"DEPENDENCIES", "build: dev-scm/git build+run: dev-libs/a[>=2] ssl? ( dev-libs/b ) run: dev-libs/c"},
                               {"DOWNLOADS", "https://x.org/${PNV}.tar.gz"}, {"HOMEPAGE", "https://x.org"}, {"DEFINED_PHASES", "configure"}, {"END", ""}},
                              *o, t);
    SAME(value(x, "EAPI"), "8");
    SAME(value(x, "LICENSE"), "|| ( BSD MIT )");
    SAME(value(x, "KEYWORDS"), "~amd64 ~x86");
    CHECK((" " + value(x, "IUSE") + " ").find("ssl ") != std::string::npos);
    CHECK((value(x, "BDEPEND") + value(x, "DEPEND")).find("dev-vcs/git") != std::string::npos);
    CHECK(value(x, "RDEPEND").find("dev-vcs/git") == std::string::npos);
    CHECK(value(x, "RDEPEND").find(">=dev-libs/a-2") != std::string::npos);
    CHECK(value(x, "RDEPEND").find("ssl? ( dev-libs/b )") != std::string::npos);
    CHECK(value(x, "RDEPEND").find("dev-libs/c") != std::string::npos);
    CHECK(value(x, "DEPEND").find("dev-libs/c") == std::string::npos);
}

static void sources() {
    SAME(tag_version("v1.2.3"), "1.2.3");
    SAME(tag_version("release-2.0-rc1"), "2.0_rc1");
    SAME(tag_version("foo_1_4"), "1.4");
    SAME(tag_version("1.0beta.2"), "1.0_beta2");
    SAME(tag_version("nightly"), "");
    char d[] = "/tmp/alm-git-test-XXXXXX";
    std::string dir = mkdtemp(d);
    make_dirs(dir + "/m/sub");
    write_file(dir + "/m/meson.build", "project('x', 'c')\na = dependency('glib-2.0', version: '>=2.1')\nb = dependency(\n  \"gtk4\")\nc = declare_dependency(link_with: l)\nt = dependency('threads')\n", 0644);
    write_file(dir + "/m/sub/meson.build", "dependency('libpng')\n", 0644);
    write_file(dir + "/m/LICENSE", "Permission is hereby granted,\nfree of charge, to any person", 0644);
    auto s = look_at_source(dir + "/m");
    SAME(s.system, "meson");
    SAME(join(s.modules), "glib-2.0 gtk4 libpng");
    SAME(s.license, "MIT");
    make_dirs(dir + "/c");
    write_file(dir + "/c/CMakeLists.txt", "pkg_check_modules(A REQUIRED IMPORTED_TARGET glib-2.0>=2.50 libpng)\npkg_check_modules(B ${X} zlib >= 1.2)\n", 0644);
    SAME(join(look_at_source(dir + "/c").modules), "glib-2.0 libpng zlib");
    make_dirs(dir + "/a");
    write_file(dir + "/a/configure.ac", "PKG_CHECK_MODULES([FOO], [glib-2.0 >= 2.4 gio-2.0], [x=1])\n", 0644);
    SAME(look_at_source(dir + "/a").system, "autotools");
    SAME(join(look_at_source(dir + "/a").modules), "gio-2.0 glib-2.0");
    make_dirs(dir + "/r");
    write_file(dir + "/r/Cargo.toml", "[package]\nname = \"x\"\ndescription = \"Does $things\"\n", 0644);
    SAME(look_at_source(dir + "/r").system, "cargo");
    SAME(look_at_source(dir + "/r").description, "Does $things");
    make_dirs(dir + "/n");
    SAME(look_at_source(dir + "/n").system, "");
    remove_tree(dir);
}

int main() {
    recipes();
    sources();
    std::printf("%d checks, %d failed\n", ran, failed);
    return failed ? 1 : 0;
}
