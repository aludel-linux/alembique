// The history of /etc, tried out in a directory of its own.
#include "etc.hpp"
#include "sys.hpp"

#include <cstdio>
#include <cstdlib>
#include <unistd.h>

using namespace rp;
static int checks, failed;
static void same(const std::string& got, const std::string& want, const char* what) {
    ++checks;
    if (got == want) return;
    ++failed;
    std::printf("%s\n  got:  %s\n  want: %s\n", what, got.c_str(), want.c_str());
}
static std::string root;
static std::string file(const std::string& p) { return read_file(root + p).value_or("(none)"); }
static void put(const std::string& p, const std::string& t, mode_t m = 0644) { make_dirs(dir_name(root + p)), write_file(root + p, t, m); }
static void link_to(const std::string& to, const std::string& at) {
    make_dirs(dir_name(root + at));
    unlink((root + at).c_str());
    if (symlink(to.c_str(), (root + at).c_str())) std::perror(at.c_str()), std::exit(2);
}
static std::string names(const std::vector<Etc::Change>& v) {
    std::string s;
    for (auto& c : v) s += std::string(!c.will ? "-" : c.was ? "~" : "+") + c.path.substr(5) + " ";
    return s;
}
static std::string mode(const std::string& p) {
    struct stat st;
    char b[8] = "none";
    if (!lstat((root + p).c_str(), &st)) std::snprintf(b, sizeof b, "%04o", unsigned(st.st_mode & 07777));
    return b;
}
int main() {
    char name[] = "/tmp/alm-etc-XXXXXX";
    root = mkdtemp(name);
    const std::string store = root + "/var/lib/alembique/etc.git", odd = "/etc/a \"b\"\\c\nd ü", binary("x\0y\r\n", 5);
    put("/etc/plain", "one\ntwo\n"), put("/etc/run.sh", "#!/bin/sh\n", 0755), put("/etc/group-only", "x", 0664), put("/etc/empty", "");
    put(odd, "odd\n"), put("/etc/binary", binary), put("/etc/deep/er/x", "deep\n"), put("/etc/gone-later", "back\n"), put("/etc/turns", "a file\n");
    put("/etc/shadow", "jan:SECRET:1::::::\n", 0600), put("/etc/shadow-", "SECRET", 0644), put("/etc/ssh/ssh_host_x_key", "SECRET", 0644), put("/etc/sudoers", "root ALL\n", 0440), put("/etc/big", std::string((1 << 20) + 1, 'x'));
    put("/etc/ld.so.cache", "made"), put("/etc/._cfg0000_plain", "proposal\n"), put("/etc/alembique/system.conf", "[packages]\n"), put("/etc/.git/config", "etckeeper's");
    put("/etc/.gitignore", "*\n"), put("/etc/.gitattributes", "* text eol=lf filter=evil\n"); // neither may count
    put("/etc/passwd", "root:x:0:0::/root:/bin/sh\njan:x:1000:1000::/home/jan:/bin/sh\npostgres:x:70:70::/:/bin/false\n");
    put("/etc/group", "root:x:0:root\nwheel:x:10:root,jan\nvideo:x:27:jan\naudio:x:18:\nssl:x:70:\n");
    link_to("/etc/init.d/sshd", "/etc/runlevels/default/sshd"), link_to("nowhere", "/etc/dangling");

    Etc etc(root);
    same(etc.then(1) ? "yes" : "no", "no", "no history yet");
    same(etc.save(1, "applied") ? "new" : "same", "new", "the first time");
    same(mode("/var/lib/alembique/etc.git"), "0700", "for root only");
    auto one = etc.then(1);
    same(one ? names(Etc::differences(etc.now(), *one)) : "none", "", "it comes out as it went in");
    if (!one) return 1;
    same(one->files == etc.now().files ? "equal" : "different", "equal", "with modes, owners and links");
    same(one->files[odd].text + "|" + one->files["/etc/binary"].text, "odd\n|" + binary, "odd names, bytes of all kinds, no filter");
    same(one->files.contains("/etc/.gitignore") ? "kept" : "ignored", "kept", "an ignore file ignores nothing");
    std::string out;
    for (const char* p : {"shadow", "shadow-", "ssh/ssh_host_x_key", "big", "ld.so.cache", "._cfg0000_plain", "alembique/system.conf", ".git/config"}) out += one->files.contains(std::string("/etc/") + p) ? "in " : "out ";
    same(out, "out out out out out out out out ", "what is left out");
    same(one->closed.contains("/etc/shadow") && one->files.contains("/etc/sudoers") ? "yes" : "no", "yes", "secrets are only named, rules are kept");
    Spawn g;
    g.argv = {"grep", "-raq", "SECRET", store};
    same(std::to_string(run(g)), "1", "no secret in the repository");
    same(etc.save(1, "again") ? "new" : "same", "same", "nothing new, no entry");
    same(etc.save(2, "applied") ? "new" : "same", "new", "a new state has an entry");

    // life goes on
    put("/etc/plain", "one\n2\n"), put("/etc/run.sh", "#!/bin/sh\n", 0644), put("/etc/new/er/file", "new\n"), put("/etc/shadow", "jan:OTHER:1::::::\nx\n", 0600);
    unlink((root + "/etc/gone-later").c_str()), unlink((root + "/etc/turns").c_str()), put("/etc/turns/x", "now a directory\n");
    unlink((root + "/etc/runlevels/default/sshd").c_str()), link_to("/etc/init.d/cupsd", "/etc/runlevels/default/cupsd"), link_to("somewhere", "/etc/dangling");
    remove_tree(root + "/etc/deep"), link_to("/usr", "/etc/deep");
    put("/etc/passwd", "root:x:0:0::/root:/bin/sh\njan:x:1000:1000::/home/jan:/bin/sh\nola:x:1001:1001::/home/ola:/bin/sh\nredis:x:75:75::/:/bin/false\n");
    put("/etc/group", "root:x:0:root\nwheel:x:10:root,ola\nvideo:x:27:jan\naudio:x:18:jan,ola\nssl:x:70:redis\n");
    etc.save(2, "before: applied"), etc.save(3, "applied");
    auto now = etc.now();
    auto d = Etc::differences(now, *one);
    same(names(d), "~dangling -deep +deep/er/x +gone-later -new/er/file ~plain ~run.sh -runlevels/default/cupsd +runlevels/default/sshd +turns -turns/x ", "what is different");
    std::vector<std::string> notes;
    std::string c;
    for (auto& x : Etc::memberships(now, *one, notes)) c += join(x) + "; ";
    same(c, "gpasswd -d jan audio; gpasswd -a jan wheel; ", "groups of people, not of services");
    same(notes.size() == 1 && notes[0].find("ola") != std::string::npos ? "ola" : "?", "ola", "an account more is only named");
    auto two = etc.then(2);
    same(two ? two->files["/etc/plain"].text : "", "one\n2\n", "a state has what it was left with");
    same(std::to_string(etc.log().size()), "4", "entries");

    auto oldest = etc.entry(etc.log().back().substr(0, 7));
    same(oldest && oldest->files == one->files ? "equal" : "different", "equal", "an entry of the log");
    same(etc.entry("--help") || etc.entry("0123456789") ? "some" : "none", "none", "no such entry");
    // and back
    put("/etc/._cfg0001_plain", "one\ntwo\n");
    etc.put_back(d);
    same(names(Etc::differences(etc.now(), *one)), "", "back as it was");
    same(file("/etc/plain") + file("/etc/turns") + file("/etc/deep/er/x") + link_target(root + "/etc/dangling"), "one\ntwo\na file\ndeep\nnowhere", "contents");
    same(mode("/etc/run.sh") + mode("/etc/new") + mode("/etc/._cfg0001_plain") + mode("/etc/._cfg0000_plain"), "0755nonenone0644", "modes, empty directories, proposals");
    same(file("/etc/shadow") + file("/etc/passwd").substr(0, 4), "jan:OTHER:1::::::\nx\nroot", "accounts stay");
    same(file("/etc/passwd").find("ola") != std::string::npos ? "ola" : "", "ola", "all of them");
    same(is_dir("/usr/er") ? "outside" : "inside", "inside", "a link that took the place of a directory is not followed");
    remove_tree(root);
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
