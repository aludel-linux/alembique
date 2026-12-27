#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#include "resolver.hpp"
#include "sys.hpp"
#include "version.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <unistd.h>

using namespace rp;
static int failed = 0, ran = 0;
#define CHECK(x) (++ran, (x) ? void() : (void(++failed), void(std::printf("%s:%d: %s\n", __FILE__, __LINE__, #x))))

namespace fs = std::filesystem;
struct World { // a tiny Gentoo in a temporary directory
    fs::path root;
    World() {
        char t[] = "/tmp/alembique-test-XXXXXX";
        root = mkdtemp(t);
        put("etc/portage/repos.conf", "[DEFAULT]\nmain-repo = gentoo\n[gentoo]\nlocation = /repo\n");
        put("etc/portage/make.conf", "USE=\"ssl -x11\"\n");
        put("repo/profiles/repo_name", "gentoo\n");
        put("repo/metadata/layout.conf", "masters =\n");
        put("repo/profiles/base/make.defaults",
            "ARCH=\"amd64\"\nACCEPT_KEYWORDS=\"${ARCH}\"\nACCEPT_LICENSE=\"*\"\nUSE=\"x11 nls\"\n");
        put("repo/metadata/md5-cache/x/none-0", "SLOT=0\n");
        fs::create_symlink("../../repo/profiles/base", root / "etc/portage/make.profile");
    }
    ~World() { fs::remove_all(root); }
    void put(const std::string& p, const std::string& s) {
        fs::create_directories((root / p).parent_path());
        std::ofstream(root / p) << s;
    }
    void ebuild(const std::string& cpv, const std::string& extra = "") {
        std::string kw = extra.find("KEYWORDS=") == extra.npos ? "KEYWORDS=amd64\n" : "";
        std::string sl = extra.find("SLOT=") == extra.npos ? "SLOT=0\n" : "";
        put("repo/metadata/md5-cache/" + cpv, "EAPI=8\n" + kw + sl + extra);
    }
    void installed(const std::string& cpv, const std::string& slot = "0", const std::string& rdep = "",
                   const std::string& iuse = "", const std::string& use = "") {
        std::string d = "var/db/pkg/" + cpv + "/";
        put(d + "SLOT", slot);
        put(d + "EAPI", "8");
        put(d + "repository", "gentoo");
        put(d + "KEYWORDS", "amd64");
        put(d + "RDEPEND", rdep);
        put(d + "IUSE", iuse);
        put(d + "USE", use);
    }
    // The plan as "a-1 b-2", with "!" at the end when there are errors.
    std::string plan(const std::string& what, Options o = {}, const std::string& world = "") {
        Config c(root.string());
        Installed i(c);
        Tree t(c);
        std::vector<Atom> a, w;
        each_word(what, [&](sv s) { a.push_back(*parse_atom(s)); });
        each_word(world, [&](sv s) { w.push_back(*parse_atom(s)); });
        Result r = Resolver(c, t, i, o).solve(a, {}, w);
        std::string out;
        for (auto& m : r.merges) out += (out.empty() ? "" : " ") + m.pkg->cpv().substr(2);
        for (auto& c : r.changes) out += " " + c.file.substr(8);
        if (!r.blocks.empty()) out += " block";
        if (!r.errors.empty()) out += " !";
        return out;
    }
};

static void versions() {
    const char* order[] = {"0.9", "1_alpha", "1_alpha2", "1_beta", "1_pre1", "1_rc1", "1", "1-r1", "1_p1", "1_p2",
                           "1.0", "1.01", "1.1", "1.1a", "1.1b", "1.2", "1.10", "2", "10", "20250101"};
    for (size_t i = 0; i < std::size(order); ++i)
        for (size_t j = 0; j < std::size(order); ++j) {
            int want = (i > j) - (i < j), got = vercmp(order[i], order[j]);
            CHECK(want == got);
            if (want != got) std::printf("  %s vs %s: %d\n", order[i], order[j], got);
        }
    CHECK(vercmp("1.0-r0", "1.0") == 0);
    CHECK(vercmp("1.010", "1.01") == 0);
    CHECK(split_pf("gtk+-2.24-r1")->first == "gtk+");
    CHECK(split_pf("font-adobe-100dpi-1.0.4")->first == "font-adobe-100dpi");
    CHECK(!split_pf("no-version"));
}

static void atoms() {
    for (const char* s : {"a/b", ">=a/b-1.2-r3", "~a/b-1", "=a/b-1.2*", "!!<a/b-3", "a/b:0/1=", "a/b:=", "a/b:*",
                          "a/b:2::gentoo[x,-y,z?,!w?,v=,!u=,t(+),-s(-)]"}) {
        auto a = parse_atom(s);
        CHECK(a && a->str() == s);
    }
    for (const char* s : {"a", "a/", ">=a/b", "a/b[", "a/b/c", "a/b:", "*/*", "=a/b-1[-x?]"}) CHECK(!parse_atom(s));
    CHECK(parse_atom("*/*", true));
    CHECK(parse_atom("=a/b-1.2*")->matches_version("1.2.3"));
    CHECK(!parse_atom("=a/b-1.2*")->matches_version("1.20"));
    CHECK(parse_atom("~a/b-1.2")->matches_version("1.2-r7"));
    CHECK(!parse_dep("|| ( a/b").ok);
    CHECK(!parse_dep("a/b )").ok);
    CHECK(parse_dep("x? ( a/b || ( c/d ( e/f g/h ) ) ) !a/z").atoms.size() == 5);
}

static void plans() {
    Options u{.update = true, .deep = true, .newuse = true};
    {
        World w; // an overlay may mask what another repository has; its other masks stay its own
        w.put("etc/portage/repos.conf", "[DEFAULT]\nmain-repo = gentoo\n[gentoo]\nlocation = /repo\n[over]\nlocation = /over\n");
        w.put("over/profiles/repo_name", "over\n");
        w.put("over/profiles/package.mask", ">=x/a-2::gentoo\nx/b\n");
        for (const char* p : {"x/a-1", "x/a-2", "x/b-1"}) w.ebuild(p);
        CHECK(w.plan("x/a x/b") == "a-1 b-1");
    }
    {
        World w; // installed packages follow today's ebuild, but keep what := was built against
        w.installed("x/app-1", "0", "x/gone x/lib:0/1=");
        w.installed("x/lib-1", "0/1");
        w.ebuild("x/gone-1");
        w.ebuild("x/fresh-1");
        w.ebuild("x/lib-1", "SLOT=0/1\n");
        w.ebuild("x/app-1", "RDEPEND=x/fresh x/lib:=\n");
        CHECK(w.plan("x/app", u, "x/app") == "fresh-1");
        CHECK(w.plan("x/app", {.update = true, .deep = true, .dynamic_deps = false}, "x/app") == "gone-1");
    }
    {
        World w; // what an installed package needs to run comes before those that are built against that package
        w.installed("x/app-1", "0", "x/mid");
        w.installed("x/mid-1", "0", "x/zlib");
        w.installed("x/zlib-1");
        w.ebuild("x/app-2", "DEPEND=x/mid\nRDEPEND=x/mid\n");
        w.ebuild("x/mid-1", "RDEPEND=x/zlib\n");
        w.ebuild("x/zlib-2");
        CHECK(w.plan("x/app", u, "x/app") == "zlib-2 app-2");
        w.ebuild("x/zlib-2", "RDEPEND=x/app\n"); // unless they need each other
        CHECK(!w.plan("x/app", u, "x/app").ends_with("!"));
    }
    {
        World w; // the installed library lacks what this one asks for, so the new one comes first, whatever needs whom besides
        w.installed("x/cap-1", "0", "", "two"), w.installed("x/pam-1", "0", "", "two");
        w.put("etc/portage/make.conf", "USE=\"two\"\n");
        w.ebuild("x/cap-1", "IUSE=two\nDEPEND=x/pam[two?]\n");
        w.ebuild("x/log-1", "DEPEND=x/cap\nRDEPEND=x/cap\n");
        w.ebuild("x/pam-1", "IUSE=two\nDEPEND=x/log\nRDEPEND=x/log\n");
        CHECK(w.plan("x/cap x/pam", {.newuse = true}) == "log-1 pam-1 cap-1");
        w.ebuild("x/pam-1", "IUSE=two\nDEPEND=x/cap[two?]\n"); // both ask for more than is there
        CHECK(!w.plan("x/cap x/pam", {.newuse = true}).ends_with("!"));
        w.ebuild("x/log-1", "DEPEND=x/new\n"), w.ebuild("x/new-1", "DEPEND=x/log\n"); // and here is nothing at all
        CHECK(w.plan("x/log").ends_with("!"));
    }
    {
        World w; // order, keywords, USE conditionals
        w.ebuild("x/app-1", "IUSE=ssl x11 +doc\nRDEPEND=ssl? ( x/ssl ) x11? ( x/x11 ) doc? ( x/doc )\nBDEPEND=x/make\n");
        w.ebuild("x/ssl-1");
        w.ebuild("x/ssl-2", "KEYWORDS=~amd64\n");
        w.ebuild("x/doc-1");
        w.ebuild("x/make-1");
        CHECK(w.plan("x/app") == "make-1 ssl-1 doc-1 app-1" || w.plan("x/app") == "ssl-1 doc-1 make-1 app-1" ||
              w.plan("x/app") == "doc-1 make-1 ssl-1 app-1" || w.plan("x/app").ends_with(" app-1"));
        CHECK(w.plan("x/app").find("x11") == std::string::npos);
        w.put("etc/portage/package.accept_keywords", "x/ssl\n");
        CHECK(w.plan("x/ssl") == "ssl-2");
        w.put("etc/portage/package.mask", "=x/ssl-2\n");
        CHECK(w.plan("x/ssl") == "ssl-1");
        w.put("etc/portage/package.use", "x/app -doc -ssl\n");
        CHECK(w.plan("x/app") == "make-1 app-1");
    }
    {
        World w; // two requests that only an older version satisfies
        w.ebuild("x/a-1", "RDEPEND=x/lib\n");
        w.ebuild("x/b-1", "RDEPEND=<x/lib-3\n");
        for (const char* v : {"1", "2", "3"}) w.ebuild(std::string("x/lib-") + v);
        CHECK(w.plan("x/a x/b") == "lib-2 a-1 b-1");
        w.ebuild("x/c-1", "RDEPEND=>=x/lib-3\n");
        CHECK(w.plan("x/b x/c").ends_with("!"));
        w.ebuild("x/c-0.5", "RDEPEND=x/lib\n"); // backtracking to an older parent
        CHECK(w.plan("x/b x/c") == "lib-2 b-1 c-0.5");
    }
    {
        World w; // subslot change rebuilds what was linked
        w.installed("x/lib-1", "0/1");
        w.installed("x/app-1", "0", "x/lib:0/1=");
        w.ebuild("x/lib-1", "SLOT=0/1\n");
        w.ebuild("x/lib-2", "SLOT=0/2\n");
        w.ebuild("x/app-1", "RDEPEND=x/lib:=\n");
        CHECK(w.plan("x/app", u, "x/app") == "lib-2 app-1");
        CHECK(w.plan("x/lib", {}, "x/app") == "lib-2 app-1");
        CHECK(w.plan("x/app", {.update = true}, "x/app") == "");
        w.put("etc/portage/package.mask", "x/app\n"); // cannot be rebuilt, so the library has to wait
        CHECK(w.plan("x/app", u, "x/app") == "");
    }
    {
        World w; // an installed package must not break
        w.installed("x/lib-1");
        w.installed("x/app-1", "0", "<x/lib-2");
        w.ebuild("x/lib-1.5");
        w.ebuild("x/lib-2");
        w.ebuild("x/app-1", "RDEPEND=<x/lib-2\n");
        CHECK(w.plan("x/lib", {.update = true}, "x/app") == "lib-1.5");
        CHECK(w.plan("x/lib", {.update = true}) == "lib-2");
    }
    {
        World w; // any-of prefers what is installed; order in the ebuild otherwise
        w.ebuild("x/a-1", "RDEPEND=|| ( x/p x/q )\n");
        w.ebuild("x/p-1");
        w.ebuild("x/q-1");
        CHECK(w.plan("x/a") == "p-1 a-1");
        w.installed("x/q-1");
        CHECK(w.plan("x/a") == "a-1");
    }
    {
        World w; // USE dependencies, newuse, blockers, cycles, REQUIRED_USE
        w.ebuild("x/a-1", "RDEPEND=x/lib[foo]\n");
        w.ebuild("x/lib-1", "IUSE=foo\n");
        CHECK(w.plan("x/a") == "lib-1 a-1 use");
        w.installed("x/lib-1", "0", "", "ssl", "");
        w.ebuild("x/lib-1", "IUSE=ssl\n");
        CHECK(w.plan("x/lib", u, "x/lib") == "lib-1");
        w.installed("x/old-1");
        w.ebuild("x/new-1", "RDEPEND=!x/old\n");
        CHECK(w.plan("x/new") == "new-1"); // nothing needs x/old, so it makes room
        CHECK(w.plan("x/new", {}, "x/old") == "new-1 block");
        w.installed("x/jealous-1", "0", "!x/newcomer");
        w.ebuild("x/newcomer-1", "");
        CHECK(w.plan("x/newcomer") == "newcomer-1"); // the installed one that objects gives way
        CHECK(w.plan("x/newcomer", {}, "x/jealous") == "newcomer-1 block");
        w.ebuild("x/strong-1", "RDEPEND=!!x/old\n");
        CHECK(w.plan("x/strong") == "strong-1 block"); // never decided for the user
        w.ebuild("x/r1-1", "RDEPEND=x/r2\n");
        w.ebuild("x/r2-1", "RDEPEND=x/r1\n");
        CHECK(w.plan("x/r1").size() == 9);
        w.ebuild("x/d1-1", "DEPEND=x/d2\n");
        w.ebuild("x/d2-1", "DEPEND=x/d1\n");
        CHECK(w.plan("x/d1").ends_with("!"));
        w.ebuild("x/req-1", "IUSE=ssl nls\nREQUIRED_USE=ssl? ( !nls )\n");
        CHECK(w.plan("x/req") == "req-1 !");
    }
    {
        World w; // unslotted -uDN keeps a newer installed slot instead of pulling older slots as [NS]
        for (const char* v : {"14", "15", "16"}) w.ebuild(std::string("x/gcc-") + v, std::string("SLOT=") + v + "\n");
        w.ebuild("x/alt-1");
        w.ebuild("x/app-1", "RDEPEND=x/gcc x/gcc:* || ( x/gcc x/alt )\n");
        w.installed("x/gcc-16", "16");
        w.installed("x/app-1", "0", "x/gcc x/gcc:* || ( x/gcc x/alt )");
        Options ux = u;
        ux.exclude.push_back(*parse_atom("x/gcc:16"));
        CHECK(w.plan("x/gcc x/app", ux, "x/gcc x/app") == "");
        ux.exclude.push_back(*parse_atom("x/gcc:15"));
        CHECK(w.plan("x/gcc x/app", ux, "x/gcc x/app") == "");
        CHECK(w.plan("x/gcc:15", ux, "x/gcc x/app").ends_with("!")); // explicitly excluded and not installed
        Options ux16 = u;
        ux16.exclude.push_back(*parse_atom("x/gcc:16"));
        CHECK(w.plan("x/gcc:15", ux16, "x/gcc x/app") == "gcc-15"); // explicit older slot still installs
        // Masked newer slot does not pull an older slot as [NS] either.
        w.put("etc/portage/package.mask", "=x/gcc-16\n");
        CHECK(w.plan("x/gcc x/app", u, "x/gcc x/app") == "");
        // Same-slot: --exclude does not downgrade, while package.mask still does.
        w.ebuild("x/foo-1"), w.ebuild("x/foo-2");
        w.installed("x/foo-2");
        Options fx = u;
        fx.exclude.push_back(*parse_atom("=x/foo-2"));
        CHECK(w.plan("x/foo", fx, "x/foo") == "");
        w.put("etc/portage/package.mask", "=x/foo-2\n");
        CHECK(w.plan("x/foo", u, "x/foo") == "foo-1");
    }
    {
        World w; // unslotted -uDN still upgrades to a newer slot when one is available
        w.ebuild("x/gcc-15", "SLOT=15\n");
        w.ebuild("x/gcc-16", "SLOT=16\n");
        w.installed("x/gcc-15", "15");
        CHECK(w.plan("x/gcc", u, "x/gcc") == "gcc-16");
    }
}

static void settings() { // checked against Portage with tests/makeconf.py
    Vars env, out;
    parse_shell_vars(R"X(V="va l"
A="a\\b"
B='a\\b $V ${V}x \$V'
C="a\"b
c" # note
D=x#y
export E="'$V' ${none}z"
F="line \
cont"
G="${V"
)X", env, out);
    CHECK(out["A"] == "a\\b");
    CHECK(out["B"] == "a\\b va l va lx $V");
    CHECK(out["C"] == "a\"b c");
    CHECK(out["D"] == "x");
    CHECK(out["E"] == "'$V' z");
    CHECK(out["F"] == "line cont");
    CHECK(out["G"].empty());
    Vars none, plain;
    parse_shell_vars("P='$V\\x'\n", none, plain, {}, false);
    CHECK(plain["P"] == "$V\\x");
}

// A lock that is given up must be free even while a process started in between still has the descriptor.
static void locks() {
    std::string file = "/tmp/alm-unit-lock-" + std::to_string(getpid());
    Lock l(file);
    pid_t p = fork();
    if (!p) {
        { Lock copy(std::move(l)); } // giving it up there must not free it here
        pause();
        _exit(0);
    }
    usleep(50000);
    int fd = open(file.c_str(), O_RDWR | O_CLOEXEC);
    struct flock f = {};
    f.l_type = F_WRLCK;
    CHECK(fcntl(fd, F_OFD_SETLK, &f) != 0);
    l.release();
    CHECK(fcntl(fd, F_OFD_SETLK, &f) == 0);
    close(fd);
    kill(p, SIGKILL);
    waitpid(p, nullptr, 0);
    unlink(file.c_str());
}

int main() {
    locks();
    versions();
    settings();
    atoms();
    plans();
    std::printf("%d checks, %d failed\n", ran, failed);
    return failed != 0;
}
