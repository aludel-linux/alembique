#include "base.hpp"
#include "binpkg.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <unistd.h>

using namespace rp;
namespace fs = std::filesystem;
static int failed = 0, ran = 0;
#define CHECK(x) (++ran, (x) ? void() : (void(++failed), void(std::printf("%s:%d: %s\n", __FILE__, __LINE__, #x))))

struct World { // a main repository "g", another one "o"
    fs::path at;
    World() {
        char t[] = "/tmp/alm-base-XXXXXX";
        at = mkdtemp(t);
        put("etc/portage/repos.conf", "[DEFAULT]\nmain-repo = g\n[g]\nlocation = /g\n[o]\nlocation = /o\n");
        put("g/profiles/repo_name", "g\n");
        put("o/profiles/repo_name", "o\n");
        put("g/metadata/layout.conf", "masters =\n");
        put("o/metadata/layout.conf", "masters = g\n");
        put("g/profiles/base/make.defaults", "ARCH=\"amd64\"\nACCEPT_KEYWORDS=\"amd64\"\nACCEPT_LICENSE=\"*\"\n");
        put("g/profiles/base/packages", "*x/sh\n");
        fs::create_symlink("../../g/profiles/base", at / "etc/portage/make.profile");
    }
    ~World() { fs::remove_all(at); }
    void put(const std::string& p, const std::string& s) {
        fs::create_directories((at / p).parent_path());
        std::ofstream(at / p) << s;
        if (p.ends_with("/Packages")) // a line in the list only counts with its file
            for (size_t i = 0; (i = s.find("\nPATH: ", i)) != std::string::npos; ++i) put("var/cache/binpkgs/" + s.substr(i + 7, s.find('\n', i + 1) - i - 7), "");
    }
    void ebuild(const std::string& repo, const std::string& cpv, const std::string& extra = "") {
        put(repo + "/metadata/md5-cache/" + cpv, "EAPI=8\nKEYWORDS=amd64\nSLOT=0\n" + extra);
    }
    void installed(const std::string& cpv, const std::string& repo, const std::string& rdep = "") {
        std::string d = "var/db/pkg/" + cpv + "/";
        put(d + "SLOT", "0"), put(d + "EAPI", "8"), put(d + "repository", repo), put(d + "KEYWORDS", "amd64"), put(d + "RDEPEND", rdep);
    }
};
static std::string names(const std::unordered_set<Pkg*>& s) {
    std::set<std::string> v;
    for (Pkg* p : s) v.insert(p->cpv());
    std::string r;
    for (auto& x : v) r += (r.empty() ? "" : " ") + x;
    return r;
}
static bool any(const std::vector<std::string>& v, const char* x) {
    for (auto& s : v)
        if (s.find(x) != s.npos) return true;
    return false;
}

static void reading() {
    World w;
    Config c(w.at.string());
    CHECK(!Base::read(c).on);
    w.put("etc/alembique/base.conf", "# nothing more\n");
    Base b = Base::read(c);
    CHECK(b.on && b.repos == std::vector<std::string>{"g"} && b.atoms.size() == 1);
    w.put("etc/alembique/base.conf", "repos g o # both\nx/editor\n");
    b = Base::read(c);
    CHECK(b.repos.size() == 2 && b.atoms.size() == 2 && b.atoms[1].cp == "x/editor");
    for (const char* bad : {"repos nowhere\n", "not a package\n", "!x/sh\n"}) {
        w.put("etc/alembique/base.conf", bad);
        bool said = false;
        try { Base::read(c); } catch (std::exception&) { said = true; }
        CHECK(said);
    }
}
static void belonging() {
    World w;
    w.put("etc/alembique/base.conf", "");
    w.installed("x/sh-1", "g", "x/libc || ( x/foreign x/own ) !x/enemy");
    w.installed("x/libc-1", "g");
    w.installed("x/foreign-1", "o");
    w.installed("x/own-1", "g", "x/deep");
    w.installed("x/deep-1", "g", "x/sh"); // round in a circle
    w.installed("x/port-1", "g", "x/libc");
    w.installed("x/enemy-1", "o");
    Config c(w.at.string());
    Installed i(c);
    Base b = Base::read(c);
    CHECK(names(b.members(c, as_installed(i))) == "x/deep-1 x/libc-1 x/own-1 x/sh-1"); // the allowed one of two
    World v;
    v.put("etc/alembique/base.conf", "x/port\n");
    v.installed("x/sh-1", "g", "|| ( x/foreign x/own )");
    v.installed("x/foreign-1", "o");
    v.installed("x/port-1", "g");
    Config d(v.at.string());
    Installed j(d);
    CHECK(names(Base::read(d).members(d, as_installed(j))) == "x/foreign-1 x/port-1 x/sh-1"); // nothing else is there
}
static void plans() {
    World w;
    w.put("etc/alembique/base.conf", "");
    w.ebuild("g", "x/sh-1", "RDEPEND=x/libc\n");
    w.ebuild("g", "x/libc-1");
    w.ebuild("g", "x/libc-2");
    w.ebuild("o", "x/libc-3");
    w.ebuild("o", "x/port-1", "RDEPEND=x/libc\n");
    w.ebuild("o", "x/greedy-1", "RDEPEND=>=x/libc-2\n");
    w.installed("x/sh-1", "g", "x/libc");
    w.installed("x/libc-1", "g");
    Config c(w.at.string());
    Installed i(c);
    Tree t(c);
    Base b = Base::read(c);
    auto solve = [&](const char* what, bool held) {
        Options o;
        if (held) b.bind(c, i, o, false);
        return Resolver(c, t, i, o).solve({*parse_atom(what)}, {}, b.atoms);
    };
    Result r = solve("x/port", true);
    CHECK(r.errors.empty() && r.merges.size() == 1 && b.objections(c, i, r.merges, false).empty()); // a port that uses the base
    r = solve("x/greedy", true);
    CHECK(!r.errors.empty()); // it wants another version there
    r = solve("x/greedy", false);
    CHECK(r.errors.empty() && any(b.objections(c, i, r.merges, false), "would replace x/libc-1 of the base"));
    r = solve("=x/libc-2", false);
    CHECK(r.errors.empty() && b.objections(c, i, r.merges, true).empty()); // the base itself moves on
    CHECK(b.objections(c, i, r.merges, false).size() == 1);
    r = solve("=x/libc-3", false);
    CHECK(any(b.objections(c, i, r.merges, true), "x/libc-3::o would become part of the base")); // never, not even with --base
    Options o;
    o.update = o.deep = true;
    b.bind(c, i, o, true);
    r = Resolver(c, t, i, o).solve({}, b.atoms, b.atoms);
    CHECK(r.errors.empty() && r.merges.size() == 1 && r.merges[0].pkg->cpv() == "x/libc-2"); // the newer one of o does not count
}

// A binary package that was built against another version than the plan has gives way to another build, or to the ebuild.
// The same when it goes into a ROOT of its own, where nobody asks what is needed for building (an installation, 2026-12-25).
static void binaries() {
    for (auto [second, elsewhere] : {std::pair(false, false), {true, false}, {false, true}, {true, true}}) {
        World w;
        w.put("g/metadata/md5-cache/x/ssl-3", "EAPI=8\nKEYWORDS=amd64\nSLOT=0/3\n");
        w.put("g/metadata/md5-cache/x/ssl-4", "EAPI=8\nKEYWORDS=amd64\nSLOT=0/4\n");
        w.ebuild("g", "x/new-1", "RDEPEND=>=x/ssl-4\n");
        for (const char* v : {"x/app-1", "x/app-2"}) w.ebuild("g", v, "RDEPEND=x/ssl:=\n");
        w.installed("x/ssl-4", "g"), w.put("var/db/pkg/x/ssl-4/SLOT", "0/4");
        std::string build = "CPV: x/app-2\nPATH: x/app-2-%.gpkg.tar\nREPO: g\nBUILD_TIME: %00\nRDEPEND: x/ssl:0/#=\nPDEPEND: x/ssl:0/#=\n\n", all = "PACKAGES: 1\n\n";
        auto add = [&](char n, char ssl) {
            for (char ch : build) all += ch == '%' ? n : ch == '#' ? ssl : ch;
        };
        add('9', '3');
        if (second) add('1', '4');
        w.put("var/cache/binpkgs/Packages", all);
        Config c(w.at.string());
        Installed i(c);
        Tree t(c);
        Context ctx(c);
        BinStore bins(ctx);
        bins.load_local();
        CHECK(bins.count() == (second ? 2 : 1));
        {
            fs::rename(w.at / "var/cache/binpkgs/x/app-2-9.gpkg.tar", w.at / "away");
            BinStore fewer(ctx);
            fewer.load_local();
            CHECK(fewer.count() == (second ? 1 : 0)); // its file is gone, its line is not
            fs::rename(w.at / "away", w.at / "var/cache/binpkgs/x/app-2-9.gpkg.tar");
        }
        Options o;
        o.usepkg = true, o.elsewhere = elsewhere;
        o.find_binary = [&](Pkg& p) { bins.find_for(p, i, t); };
        Result r = Resolver(c, t, i, o).solve({*parse_atom("x/new"), *parse_atom("x/app")}, {}, {});
        CHECK(r.errors.empty() && r.merges.size() == 2);
        for (auto& m : r.merges)
            if (m.pkg->cp == "x/app") CHECK(m.pkg->cpv() == "x/app-2" && m.pkg->binary.ends_with(second ? "x/app-2-1.gpkg.tar" : "") && m.pkg->binary.empty() == !second);
    }
}

// What was to be built again for a newer library stays when the plan ends without that library (CI, 2026-12-27).
static void stale_rebuild() {
    for (bool held : {true, false}) {
        World w;
        for (const char* v : {"3", "4"}) w.ebuild("g", std::string("x/ssl-") + v, std::string("SLOT=0/") + v + "\n");
        w.installed("x/ssl-3", "g"), w.put("var/db/pkg/x/ssl-3/SLOT", "0/3");
        w.ebuild("g", "x/app-1", "RDEPEND=x/ssl:=\n"), w.installed("x/app-1", "g", "x/ssl:0/3=");
        w.ebuild("g", "x/old-1", held ? "RDEPEND=<x/ssl-4\n" : ""), w.installed("x/old-1", "g", held ? "<x/ssl-4" : "");
        Config c(w.at.string());
        Installed i(c);
        Tree t(c);
        for (auto world : {std::vector{*parse_atom("x/app"), *parse_atom("x/old")}, {*parse_atom("x/old"), *parse_atom("x/app")}}) {
            Options o;
            o.update = o.deep = true;
            Result r = Resolver(c, t, i, o).solve({}, world, world);
            CHECK(r.errors.empty() && r.merges.size() == (held ? 0 : 2));
            for (auto& m : r.merges) CHECK(m.rebuild == (m.pkg->cp == "x/app"));
        }
    }
}

// The same when only the binary package of what would be built again wants the old library.
static void stale_binary() {
    World w;
    for (const char* v : {"3", "4"}) w.ebuild("g", std::string("x/ssl-") + v, std::string("SLOT=0/") + v + "\n");
    w.installed("x/ssl-3", "g"), w.put("var/db/pkg/x/ssl-3/SLOT", "0/3");
    std::vector<Atom> world;
    std::string all = "PACKAGES: 2\n\n";
    for (std::string n : {"x/app", "x/bpp"}) {
        w.ebuild("g", n + "-1", "RDEPEND=x/ssl:=\n"), w.installed(n + "-1", "g", "x/ssl:0/3=");
        world.push_back(*parse_atom(n));
        all += "CPV: " + n + "-1\nPATH: " + n + "-1-1.gpkg.tar\nREPO: g\nBUILD_TIME: 100\nRDEPEND: x/ssl:0/3=\n\n";
    }
    w.put("var/cache/binpkgs/Packages", all);
    Config c(w.at.string());
    Installed i(c);
    Tree t(c);
    Context ctx(c);
    BinStore bins(ctx);
    bins.load_local();
    CHECK(bins.count() == 2);
    Options o;
    o.update = o.deep = o.usepkg = true;
    o.find_binary = [&](Pkg& p) { bins.find_for(p, i, t); };
    Result r = Resolver(c, t, i, o).solve({}, world, world);
    // Either everything moves to the new library, or nothing is touched; never the same again for nothing.
    CHECK(r.errors.empty() && (r.merges.empty() || std::any_of(r.merges.begin(), r.merges.end(), [](auto& m) { return m.pkg->cpv() == "x/ssl-4"; })));
}

// Packages that somebody copied into PKGDIR count without a line in the list; what is damaged or has the wrong name does not.
static void copied() {
    World w;
    w.ebuild("g", "x/app-1");
    const std::string dir = (w.at / "var/cache/binpkgs").string(), made = (w.at / "made").string();
    auto pack = [&](const std::string& to, const std::string& pf, const std::string& slot = "0") {
        fs::remove_all(made);
        for (auto& [n, v] : std::map<std::string, std::string>{{"PF", pf}, {"CATEGORY", "x"}, {"SLOT", slot}, {"BUILD_TIME", "7"}, {"BUILD_ID", "1"}}) w.put("made/" + pf + "/metadata/" + n, v + "\n");
        fs::create_directories(fs::path(dir + "/" + to).parent_path());
        const std::string c = "cd '" + made + "/" + pf + "' && : > gpkg-1 && tar -cf metadata.tar metadata && rm -r metadata && : > image.tar && cd .. && tar -cf '" + dir + "/" + to + "' " + pf + "/gpkg-1 " + pf + "/metadata.tar " + pf + "/image.tar";
        CHECK(!std::system(c.c_str()));
    };
    Config c(w.at.string());
    Context ctx(c);
    auto look = [&](size_t want, size_t wrong, const std::string& slot) {
        BinStore b(ctx);
        b.load_local();
        CHECK(b.count() == want && b.warnings.size() == wrong);
        auto v = b.all_of("x/app");
        CHECK(slot.empty() ? v.empty() : v.size() == 1 && v[0].ver == "1" && ("\n" + v[0].data).find("\nSLOT=" + slot + "\n") != std::string::npos);
    };
    look(0, 0, "");
    CHECK(!fs::exists(dir + "/Packages")); // nothing new, nothing written
    pack("x/app/app-1-1.gpkg.tar", "app-1");
    pack("x/other-2.gpkg.tar", "other-2");
    look(2, 0, "0");
    const std::string list = read_file(dir + "/Packages").value_or("");
    CHECK(list.find("PACKAGES: 2\n") != std::string::npos && list.find("\nPATH: x/app/app-1-1.gpkg.tar\n") != std::string::npos);
    look(2, 0, "0");
    CHECK(read_file(dir + "/Packages") == list); // known now
    fs::create_directories(dir + "/All");
    fs::rename(dir + "/x/other-2.gpkg.tar", dir + "/All/other-2.gpkg.tar"); // moved
    look(2, 0, "0");
    pack("x/app/app-1-1.gpkg.tar", "app-1", "5/6"); // another one in its place
    fs::last_write_time(dir + "/x/app/app-1-1.gpkg.tar", fs::file_time_type::clock::now() + std::chrono::seconds(9));
    look(2, 0, "5/6");
    w.put("var/cache/binpkgs/x/broken-1.gpkg.tar", "no package");
    w.put("var/cache/binpkgs/x/broken-1.tbz2", std::string(60, 'x') + "STOP");
    pack("x/app-1-1.gpkg.tar", "app-1"); // that one belongs into x/app
    pack("y/app-1.gpkg.tar", "app-1");
    w.put("var/cache/binpkgs/x/app-3.gpkg.tar.partial", "on its way");
    look(2, 4, "5/6");
}

// A binary built against a library that is gone must not cost another package its newest version.
// (This small case went well before Resolver::drop_rival, too; what needed it was the plan of a whole desktop.)
static void rivals() {
    World w;
    w.put("g/metadata/md5-cache/x/ssl-4", "EAPI=8\nKEYWORDS=amd64\nSLOT=0/4\n");
    w.ebuild("g", "x/app-2", "RDEPEND=x/ssl:=\n");
    w.ebuild("g", "x/lib-1");
    w.ebuild("g", "x/lib-2", "RDEPEND=x/ssl\n");
    w.put("var/cache/binpkgs/Packages", "PACKAGES: 1\n\nCPV: x/app-2\nPATH: x/app-2-1.gpkg.tar\nREPO: g\nBUILD_TIME: 5\nRDEPEND: x/ssl:0/3=\n\n");
    Config c(w.at.string());
    Installed i(c);
    for (bool first : {false, true}) {
        Tree t(c);
        Context ctx(c);
        BinStore bins(ctx);
        bins.load_local();
        Options o;
        o.usepkg = true;
        o.find_binary = [&](Pkg& p) { bins.find_for(p, i, t); };
        std::vector<Atom> want{*parse_atom("x/app"), *parse_atom("x/lib")};
        if (first) std::swap(want[0], want[1]);
        Result r = Resolver(c, t, i, o).solve(want, {}, {});
        CHECK(r.errors.empty() && r.merges.size() == 3);
        for (auto& m : r.merges) CHECK(m.pkg->binary.empty() && m.pkg->cpv() != "x/lib-1");
    }
}

// A compiler that needs an earlier one of itself: not the one that is to be built.
static void itself() {
    for (bool there : {false, true}) {
        World w;
        w.ebuild("g", "x/go-3", "BDEPEND=|| ( >=x/go-2 >=x/boot-2 )\n");
        w.ebuild("g", "x/boot-2");
        if (there) w.installed("x/go-2", "g");
        Config c(w.at.string());
        Installed i(c);
        Tree t(c);
        Options o;
        o.update = true;
        Result r = Resolver(c, t, i, o).solve({*parse_atom("x/go")}, {}, {});
        CHECK(r.errors.empty() && r.merges.size() == (there ? 1 : 2));
        CHECK(!r.merges.empty() && r.merges[0].pkg->cpv() == (there ? "x/go-3" : "x/boot-2")); // first what it is built with
    }
}

// SLOT=0/0 in an ebuild is the same as 0, and a binary of another subslot is another thing.
static void slots() {
    for (auto [ebuild, binary, taken] : {std::tuple("0/0", "0/0", true), {"0/0", "0", true}, {"0", "0/0", true}, {"0/1", "0/1", true}, {"0/1", "0", false}, {"1", "0", false}}) {
        World w;
        w.put("g/metadata/md5-cache/x/lib-1", std::string("EAPI=8\nKEYWORDS=amd64\nSLOT=") + ebuild + "\n");
        w.put("var/cache/binpkgs/Packages", std::string("PACKAGES: 1\n\nCPV: x/lib-1\nPATH: x/lib-1-1.gpkg.tar\nREPO: g\nBUILD_TIME: 5\nSLOT: ") + binary + "\n\n");
        Config c(w.at.string());
        Installed i(c);
        Tree t(c);
        Context ctx(c);
        BinStore bins(ctx);
        bins.load_local();
        Options o;
        o.usepkg = true;
        o.find_binary = [&](Pkg& p) { bins.find_for(p, i, t); };
        Result r = Resolver(c, t, i, o).solve({*parse_atom("x/lib")}, {}, {});
        CHECK(r.merges.size() == 1 && r.merges[0].pkg->binary.empty() == !taken);
    }
}

static void environment() { // /etc/profile.env is read again for each package: the one before may have changed it
    World w;
    w.ebuild("g", "x/a-1"), w.ebuild("g", "x/b-1");
    w.put("etc/portage/make.conf", "FROM_CONF=conf\nCONFIG_PROTECT=\"/srv\"\n");
    w.put("etc/portage/package.env", "x/b own\n"), w.put("etc/portage/env/own", "ALM_T=own\n");
    w.put("etc/profile.env", "export PATH='/usr/bin'\nexport ALM_T='old'\nexport ALM_GONE='1'\nexport FROM_CONF='low'\nexport CONFIG_PROTECT='/a'\n");
    Config c(w.at.string());
    Tree t(c);
    auto now = [&](const char* k, const char* cp = "x/a") {
        Vars v = c.package_vars(*t.versions(cp).front());
        auto i = v.find(k);
        return i == v.end() ? std::string("-") : i->second;
    };
    CHECK(now("PATH") == "/usr/bin" && now("ALM_T") == "old" && now("ALM_GONE") == "1" && now("FROM_CONF") == "conf");
    CHECK(c.get("CONFIG_PROTECT") == "/a /srv" && now("ALM_T", "x/b") == "own");
    w.put("etc/profile.env", "export PATH='/usr/bin:/usr/lib/llvm/23/bin'\nexport ALM_T='new'\nexport ALM_ADDED='2'\nexport FROM_CONF='lower'\nexport CONFIG_PROTECT='/b /a'\n");
    CHECK(now("PATH") == "/usr/bin:/usr/lib/llvm/23/bin");
    CHECK(now("ALM_T") == "new" && now("ALM_ADDED") == "2");
    CHECK(now("ALM_GONE") == "-");
    CHECK(now("FROM_CONF") == "conf"); // make.conf stays above it
    CHECK(now("ALM_T", "x/b") == "own"); // and so does package.env
    CHECK(c.get("CONFIG_PROTECT") == "/a /b /srv" && now("CONFIG_PROTECT") == "/a /b /srv");
    fs::remove(w.at / "etc/profile.env");
    CHECK(now("PATH") == "/usr/bin"); // a moment without the file changes nothing
}

// Held base slots must not make -uDN @world pull older slots as [NS].
static void slotted_base() {
    World w;
    w.put("etc/alembique/base.conf", "x/llvm\nx/llvm:22\n");
    for (const char* v : {"5.0", "5.1", "5.3"}) w.ebuild("g", std::string("x/sh-") + v, std::string("SLOT=") + v + "\n");
    for (const char* v : {"20", "21", "22", "23"}) w.ebuild("g", std::string("x/llvm-") + v, std::string("SLOT=") + v + "\n");
    w.ebuild("g", "x/app-1", "RDEPEND=x/sh x/sh:* x/llvm\n");
    w.ebuild("o", "x/olduser-1", "RDEPEND=x/llvm:21\n");
    w.installed("x/sh-5.3", "g"), w.put("var/db/pkg/x/sh-5.3/SLOT", "5.3");
    w.installed("x/llvm-22", "g"), w.put("var/db/pkg/x/llvm-22/SLOT", "22");
    w.installed("x/llvm-23", "g"), w.put("var/db/pkg/x/llvm-23/SLOT", "23");
    w.installed("x/app-1", "g", "x/sh x/sh:* x/llvm");
    Config c(w.at.string());
    Installed i(c);
    Tree t(c);
    Base b = Base::read(c);
    std::vector<Atom> world = b.atoms;
    world.push_back(*parse_atom("x/app"));
    Options o;
    o.update = o.deep = o.newuse = true;
    b.bind(c, i, o, false);
    Result r = Resolver(c, t, i, o).solve({}, world, world);
    CHECK(r.errors.empty() && r.merges.empty());
    // An explicit request for an older slot from a port still installs that slot.
    r = Resolver(c, t, i, o).solve({*parse_atom("x/olduser")}, {}, world);
    CHECK(r.errors.empty() && r.merges.size() == 2 && b.objections(c, i, r.merges, false).empty());
    // A newer slot in the tree does not touch a held base slot without --base, but --base upgrades it.
    w.ebuild("g", "x/sh-6.0", "SLOT=6.0\n");
    Tree t2(c);
    r = Resolver(c, t2, i, o).solve({}, world, world);
    CHECK(r.errors.empty() && r.merges.empty());
    Options ob;
    ob.update = ob.deep = ob.newuse = true;
    b.bind(c, i, ob, true);
    r = Resolver(c, t2, i, ob).solve({}, world, world);
    CHECK(r.errors.empty() && r.merges.size() == 1 && r.merges[0].pkg->cpv() == "x/sh-6.0");
}

int main() {
    reading(), belonging(), plans(), binaries(), copied(), stale_rebuild(), stale_binary(), rivals(), itself(), slots(), environment(), slotted_base();
    std::printf("%d checks, %d failed\n", ran, failed);
    return failed != 0;
}
