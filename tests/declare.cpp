// How /etc/alembique/system.conf is read and what is written from it.
#include "declare.hpp"
#include "sys.hpp"

#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>

using namespace rp;
static int checks, failed;
static void same(const std::string& got, const std::string& want, const char* what) {
    ++checks;
    if (got == want) return;
    ++failed;
    std::printf("%s\n  got:  %s\n  want: %s\n", what, got.c_str(), want.c_str());
}
static Description read(const std::string& text) {
    char name[] = "/tmp/alm-declare-XXXXXX";
    close(mkstemp(name));
    write_file(name, text, 0600);
    auto d = parse_description(name, "here");
    unlink(name);
    for (auto& e : d.errors) e.erase(0, e.find(':') + 1);
    return d;
}
static std::string names(const Description& d) {
    std::string s;
    for (auto& p : d.packages) s += p.atom + (p.plain() ? " " : "! ");
    return s;
}
// The text after packages were installed or removed by hand; "|" and what was said.
static std::string after(const std::string& text, const Wanted& w, const std::string& included = {}) {
    char dir[] = "/tmp/alm-declare-XXXXXX";
    std::string at = mkdtemp(dir), r;
    write_file(at + "/system.conf", text, 0640);
    write_file(at + "/more.conf", included, 0644);
    try {
        r = "|" + join(describe(w, at + "/system.conf", "here"), "; ");
    } catch (const std::exception& e) {
        r = e.what();
        r = "| refused" + r.substr(r.find(','), 22);
    }
    struct stat st;
    same(!stat((at + "/system.conf").c_str(), &st) && (st.st_mode & 0777) == 0640 ? "kept" : "lost", "kept", "mode of the file");
    r = read_file(at + "/system.conf").value_or("") + (included.empty() ? "" : "&" + read_file(at + "/more.conf").value_or("")) + r;
    remove_tree(at);
    return r;
}
int main() {
    {
        const std::string t = "[use]\nwayland\n\n[packages]\n# tools\nnano jq  zip # small ones\nffmpeg +x264 -vaapi   # films\n\n# next\n[mask]\na/b\n";
        same(after(t, {{"app-arch/lzip"}, {}, {}}), "[use]\nwayland\n\n[packages]\n# tools\nnano jq  zip # small ones\nffmpeg +x264 -vaapi   # films\napp-arch/lzip\n\n# next\n[mask]\na/b\n|+ app-arch/lzip", "installed by hand");
        same(after(t, {{"app-misc/jq", "media-video/ffmpeg"}, {}, {}}), t + "|", "it is there already");
        same(after(t, {{}, {"app-misc/jq"}, {}}), "[use]\nwayland\n\n[packages]\n# tools\nnano  zip # small ones\nffmpeg +x264 -vaapi   # films\n\n# next\n[mask]\na/b\n|- jq", "removed from the middle");
        same(after(t, {{}, {"app-editors/nano", "app-misc/jq", "app-arch/zip"}, {}}), "[use]\nwayland\n\n[packages]\n# tools\nffmpeg +x264 -vaapi   # films\n\n# next\n[mask]\na/b\n|- zip; - jq; - nano", "a whole line removed");
        same(after(t, {{}, {"media-video/ffmpeg"}, {}}), "[use]\nwayland\n\n[packages]\n# tools\nnano jq  zip # small ones\n\n# next\n[mask]\na/b\n|- ffmpeg +x264 -vaapi", "settings go with their package, and it says which");
        same(after(t, {{}, {"a/b", "x/x264"}, {}}), t + "|", "a mask or a flag is no package");
        same(after(t, {{"@kde", "x/y::arbor", "x/z:2"}, {}, {}}), "[use]\nwayland\n\n[packages]\n# tools\nnano jq  zip # small ones\nffmpeg +x264 -vaapi   # films\nx/y::arbor\nx/z:2\n\n# next\n[mask]\na/b\n\n[sets]\n@kde\n|+ @kde; + x/y::arbor; + x/z:2", "a set, a repository, a slot");
        same(after("[sets]\n@kde\n@x\n[packages]", {{"x/y"}, {"@kde"}, {}}), "[sets]\n@x\n[packages]\nx/y\n|- @kde; + x/y", "a set removed, no newline at the end");
        same(after("[packages @there]\njq\n[packages @here]\nzip\n", {{"app-misc/jq"}, {"app-arch/zip"}, {}}), "[packages @there]\njq\n[packages @here]\n\n[packages]\napp-misc/jq\n|- zip; + app-misc/jq", "other computers are left alone");
        same(after("include more.conf\n", {{"x/new", "x/old"}, {"x/gone"}, {}}, "[packages]\nx/old x/gone\n"), "include more.conf\n\n[packages]\nx/new\n&[packages]\nx/old\n|- x/gone; + x/new", "included files count");
        same(after("[packages]\nx/a:2 >=x/b-1 b\n", {{}, {}, {{"x/a:2", "y/c:2"}, {"y/b", "z/b"}}}), "[packages]\nx/a:2 >=x/b-1 b\n| refused, so it was left alone", "a mistake in the file: hands off");
        same(after("[packages]\nx/a:2 >=x/b-1\nb d\n", {{}, {}, {{"x/a:2", "y/c:2"}, {"y/b", "z/b"}, {"y/d", "y/e"}}}), "[packages]\ny/c:2 >=x/b-1\nb e\n|x/a:2 is y/c:2 now; d is e now", "renamed in the repository");
    }
    same(names(read("[packages]\nnano jq  firefox # comment\nzip\n")), "nano jq firefox zip ", "several on a line");
    same(names(read("[packages]\nnano:0 dev-vcs/git\n")), "", "short and full names are not mixed on a line");
    same(names(read("[packages]\ndev-vcs/git app-misc/jq\nffmpeg +x264 -vaapi ~amd64\n")), "dev-vcs/git app-misc/jq ffmpeg! ", "full names, and one with settings");
    same(join(read("[packages]\napp-misc/jq x264\n").errors), "2: what is x264? Flags are written +flag or -flag, keywords ~amd64", "a flag without a sign");
    same(join(read("[packages]\nnano jq +x\n").errors), "2: a package with settings needs a line of its own", "whose flag would it be");
    same(join(read("nano\n").errors), "1: this line is in no section", "no section");
    same(join(read("[pakages]\n").errors), "1: no such section: [pakages]", "misspelt section");
    same(names(read("[packages @there]\nnano\n[packages @here]\njq\n")), "jq ", "sections for one computer");
    auto d = read("[use]\nwayland -gnome\n[packages]\nmedia-libs/mesa +x -y VIDEO_CARDS: intel radeonsi\n[settings]\na/b ~amd64 license:L env:e\n[mask]\n>=c/d-2\n");
    auto f = d.portage();
    same(f["package.use"], "*/* wayland -gnome\nmedia-libs/mesa x -y VIDEO_CARDS: intel radeonsi\n", "package.use");
    same(f["package.accept_keywords"] + f["package.license"] + f["package.env"] + f["package.mask"], "a/b ~amd64\na/b L\na/b e\n>=c/d-2\n", "the other files");
    d.chosen.push_back({"package.use", ">=e/f-1 g", "h/i-1"});
    same(d.portage()["package.use"], f["package.use"] + "# chosen by alm for what only comes along\n>=e/f-1 g\n", "what alm chose is marked");
    char name[] = "/tmp/alm-declare-XXXXXX";
    close(mkstemp(name));
    d.chosen.clear();
    write_file(name, d.text(), 0600);
    same(parse_description(name, "here").text(), d.text(), "written and read again");
    unlink(name);
    // [system] and [env]
    d = read("[system]\nprofile default/linux/amd64/23.0\nrepo guru\nrepo own https://x.org/o.git priority=5 # mine\nrepo here /srv/here\n"
             "COMMON_FLAGS=\"-O2 -pipe\" CFLAGS=\"${COMMON_FLAGS}\"\nA='x # y' # text\n[system @here]\nMAKEOPTS=-j4\n[system @there]\nMAKEOPTS=-j99\n"
             "[env gcc]\nCC=gcc CXX=g++\n[packages]\nzip env:gcc\n");
    same(join(d.errors), "", "a whole [system]");
    same(d.machine.profile, "default/linux/amd64/23.0", "profile");
    same(shell_text(d.machine.vars), "COMMON_FLAGS=\"-O2 -pipe\"\nCFLAGS=\"${COMMON_FLAGS}\"\nA=\"x # y\"\nMAKEOPTS=-j4\n", "variables, the ones for this computer last");
    same(repos_text(d.machine),
         "[guru]\nlocation = /var/db/repos/guru\nsync-type = git\nsync-uri = https://github.com/gentoo-mirror/guru.git\n"
         "[own]\nlocation = /var/db/repos/own\npriority = 5\nsync-type = git\nsync-uri = https://x.org/o.git\n[here]\nlocation = /srv/here\n",
         "repos.conf");
    same(d.portage()["package.env"], "zip alm-system/gcc\n", "a file for env: of the description");
    same(shell_text(d.machine.env["gcc"]), "CC=gcc\nCXX=g++\n", "what is in it");
    same(shell_text(read("[system]\nA=1\nA=\"${A} 2\"\nB=1\nB=2\n").machine.vars), "A=1\nA=\"${A} 2\"\nB=2\n", "the last word counts");
    same(join(read("[system]\nUSE=x\n").errors), "2: flags for everything belong into [use]", "USE in [system]");
    same(join(read("[system]\nprofile ../../x\n").errors), "2: a profile is written as default/linux/amd64/23.0/desktop, or REPOSITORY:PATH", "profile");
    same(join(read("[system]\nrepo a/b\n").errors), "2: a repository is written as: repo NAME [ADDRESS or /DIRECTORY] [option=value]", "name of a repository");
    same(std::to_string(read("[system]\nCFLAGS=\"-O2\n").errors.size()), "1", "open quote");
    same(std::to_string(read("[packages]\nzip\n").machine.given), "0", "without [system]");
    // binhost and [base]
    const char* host = "[system]\nbinhost gentoo https://x.org/x86-64 priority=1 verify-signature=true\n";
    d = read(host);
    same(join(d.errors), "", "a binhost");
    same(binhosts_text(d.machine), "[gentoo]\npriority = 1\nsync-uri = https://x.org/x86-64\nverify-signature = true\n", "binrepos.conf");
    same(d.machine.text(), "\n[system]\nbinhost gentoo https://x.org/x86-64 priority=1 verify-signature=true\n", "a binhost is written as it was read");
    same(join(read("[system]\nbinhost gentoo https://x.org verify-signature=ture\n").errors), "2: verify-signature= is true or false", "a slip must not switch the check off");
    same(std::to_string(read("[system]\nbinhost gentoo\n").errors.size() + read("[system]\nbinhost gentoo priority=1\n").errors.size()), "2", "a binhost without an address");
    same(std::to_string(read("[system]\nbinhost a https://x.org\nbinhost a https://y.org\n").machine.binhosts.size()), "1", "the last word counts for a binhost, too");
    auto m = binhost_meaning("a", {{"sync-uri", "https://x.org/"}, {"verify-signature", "Yes"}, {"frozen", "false"}, {"location", "/var/cache/binhost/a"}});
    same(std::to_string(m.size()) + m["sync-uri"] + m["verify-signature"], "2https://x.orgtrue", "what the options of a binhost mean");
    d = read("[base]\nrepos gentoo own\nbtrfs-progs\n[base @there]\nrepos bad\n[packages]\nzip\n");
    same(join(d.errors) + d.base_text(), "repos gentoo own\nbtrfs-progs\n", "[base]");
    d = read("[base]\n");
    same(std::to_string(d.base) + d.text(), "1\n[base]\n\n[packages]\n", "an empty [base] counts");
    same(std::to_string(read("[packages]\nzip\n").base), "0", "without [base]");
    same(join(read("[base]\nrepos\n").errors), "2: repos needs the names of repositories", "repos without names");
    auto over = [](const std::string& own, const Machine::Values& vars, const std::vector<std::string>& use) {
        std::string s;
        for (auto& [a, b] : overruled(own, vars, use)) s += a + " < " + b + "\n";
        return s;
    };
    same(over("A=1\nMAKEOPTS=\"-j9\"\nB=2\n", {{"MAKEOPTS", "-j4"}, {"B", "2"}, {"C", "3"}}, {}), "2  MAKEOPTS=\"-j9\" < MAKEOPTS=\"-j4\"\n", "a line of make.conf that the description overrules");
    same(over("O=\"-O2\"\nCFLAGS=\"${O} -pipe\"", {{"O", "-O2"}, {"CFLAGS", "${O} -pipe"}}, {}), "", "the same value, written differently or not");
    same(over("X=1\nexport X=2\n", {{"X", "3"}}, {}), "2  X=\"2\" < X=\"3\"\n", "the last of two lines");
    same(over("\nUSE=\"a -b c\"\n", {}, {"-a", "b", "c", "d"}), "2  USE=\"a\" < [use] -a\n2  USE=\"-b\" < [use] b\n", "flags the other way round");
    same(over("USE=\"a\"\n", {}, {"-a", "a"}), "", "the last word in [use] counts");
    same(over("", {{"X", "3"}}, {"a"}), "", "nothing of one's own");
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
