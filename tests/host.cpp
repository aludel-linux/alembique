// The sections of /etc/alembique/system.conf that are about everything besides packages, tried out in a directory of their own.
#include "host.hpp"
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
static Host host(const std::string& text) {
    Host h;
    std::string section;
    each_line(text, [&](sv l) {
        if (l.starts_with("[")) section = l.substr(1, l.size() - 2), h.given.insert(section);
        else if (auto e = h.read(section, l, root); !e.empty()) std::printf("unexpected: %s\n", e.c_str()), ++failed;
    });
    return h;
}
static std::string wrong(const std::string& section, const std::string& line) { return Host().read(section, line, root).empty() ? "fine" : "wrong"; }
static std::string file(const std::string& p) { return read_file(root + p).value_or("(none)"); }
static void put(const std::string& p, const std::string& t, mode_t m = 0644) { make_dirs(dir_name(root + p)), write_file(root + p, t, m); }
static std::string level(const std::string& l) { return join(list_dir(root + "/etc/runlevels/" + l)); }
static HostPlan make(const std::string& text) {
    auto p = plan_host(host(text), root);
    carry_out(p, root);
    return p;
}
static std::string commands(const HostPlan& p) {
    std::string s;
    for (auto& c : p.commands) s += join(c) + "; ";
    return s;
}
static void link_to(const char* to, const char* at) {
    if (symlink(to, at)) std::perror(at), std::exit(2);
}
int main() {
    char name[] = "/tmp/alm-host-XXXXXX";
    root = mkdtemp(name);
    // reading
    const std::string all = "\n[host]\nname aludel\ntimezone Europe/Warsaw\nlocale pl_PL.UTF-8 C.UTF-8\nkeymap pl\n\n[services]\nboot seatd\ndefault dbus sshd\noff netmount\n"
                            "\n[users]\nanna wheel video shell:/bin/sh comment:\"Anna \\\"A\\\" B\"\n\n[files]\n/etc/a.conf mode:0600 \"x # y\\n\\tz\\\\\\n\"\n\n[boot]\nargs quiet loglevel=3\ntimeout 2\n\n[kernel]\n+BPF_LSM\n-FLOPPY\nLOCALVERSION=\"-az\"\nHZ=1000\n";
    same(host(all).text(), all, "written as it was read");
    same(host(host(all).text()).text(), all, "and again");
    same(host("[files]\n/etc/a \"x\"   # a comment\n").files[0].text, "x", "a comment after a quote");
    same(host("[services]\ndefault sshd dbus\noff sshd\n").text(), "\n[services]\ndefault dbus\noff sshd\n", "the last word counts");
    same(wrong("files", "/etc/a \"x") + wrong("files", "/etc/a") + wrong("files", "/etc/../root/a \"x\"") + wrong("files", "/home/a \"x\"") + wrong("files", "/etc/shadow \"x\"") + wrong("files", "/etc/portage/make.conf \"x\"") + wrong("files", "/etc/a from no-such-file"),
         "wrongwrongwrongwrongwrongwrongwrong", "files that must not be written");
    same(wrong("users", "anna password:x") + wrong("users", "-anna") + wrong("users", "anna:x") + wrong("users", "anna $(x)") + wrong("services", "sshd") + wrong("services", "default ../x") + wrong("host", "name a b") + wrong("host", "timezone ../../x") + wrong("kernel", "FOO") + wrong("kernel", "FOO=bar") + wrong("boot", "timeout x"),
         "wrongwrongwrongwrongwrongwrongwrongwrongwrongwrongwrong", "slips");
    // a small computer
    for (const char* s : {"dbus", "sshd", "seatd", "netmount", "cronie"}) put(std::string("/etc/init.d/") + s, "#!/sbin/openrc-run\n", 0755);
    for (const char* l : {"boot", "default"}) make_dirs(root + "/etc/runlevels/" + l);
    for (const char* s : {"netmount", "cronie"}) link_to((std::string("/etc/init.d/") + s).c_str(), (root + "/etc/runlevels/default/" + s).c_str());
    put("/usr/share/zoneinfo/Europe/Warsaw", "tz"), put("/etc/passwd", "root:x:0:0:root:/root:/bin/bash\nola:x:1000:1000::/home/ola:/bin/bash\n");
    put("/etc/group", "root:x:0:\nwheel:x:10:root,ola\nvideo:x:27:\naudio:x:18:ola\nola:x:1000:\n"), put("/bin/sh", "", 0755);
    put("/etc/conf.d/hostname", "# Set to the name\nhostname=\"localhost\"\n"), put("/etc/default/grub", "# mine\nGRUB_TIMEOUT=5\n"), put("/etc/a.conf", "before\n", 0640), put("/etc/locale.gen", "# text\n#pl_PL.UTF-8 UTF-8\n");
    // nothing given: nothing happens
    same(std::to_string(plan_host(Host(), root).any()), "0", "no section, nothing to do");
    auto p = plan_host(host(all), root);
    same(std::to_string(p.any()) + level("default") + file("/etc/a.conf"), "1cronie netmountbefore\n", "a plan changes nothing");
    same(commands(p), "useradd -m -s /bin/sh -G wheel,video -c Anna \"A\" B anna; ", "a new user");
    same(join(p.missing), "", "everything is there");
    p = make(all);
    same(level("default") + "|" + level("boot"), "cronie dbus sshd|seatd", "services; what the description does not name stays");
    same(link_target(root + "/etc/runlevels/default/sshd"), "/etc/init.d/sshd", "the link OpenRC makes");
    same(file("/etc/hostname") + file("/etc/conf.d/hostname"), "aludel\n# Set to the name\nhostname=\"aludel\"\n", "name");
    same(link_target(root + "/etc/localtime"), "../usr/share/zoneinfo/Europe/Warsaw", "time zone");
    same(file("/etc/locale.gen") + file("/etc/env.d/02locale"), "# text\n#pl_PL.UTF-8 UTF-8\npl_PL.UTF-8 UTF-8\nC.UTF-8 UTF-8\nLANG=\"pl_PL.UTF-8\"\n", "locales");
    same(file("/etc/default/grub"), "# mine\nGRUB_TIMEOUT=2\nGRUB_CMDLINE_LINUX_DEFAULT=\"quiet loglevel=3\"\n", "both variables of one file");
    same(file(kernel_config_file), "# Written by alm system from [kernel].\nCONFIG_BPF_LSM=y\n# CONFIG_FLOPPY is not set\nCONFIG_LOCALVERSION=\"-az\"\nCONFIG_HZ=1000\n", "kernel options");
    struct stat st;
    stat((root + "/etc/a.conf").c_str(), &st);
    same(file("/etc/a.conf") + std::to_string(st.st_mode & 0777), "x # y\n\tz\\\n" + std::to_string(0600), "a file and its mode");
    p = plan_host(host(all), root);
    p.commands.clear(); // nobody made the user
    same(std::to_string(p.any()), "0", "a second time there is nothing to do");
    // less of it
    p = make("[services]\ndefault dbus\n[files]\n/etc/b \"b\"\n");
    stat((root + "/etc/a.conf").c_str(), &st);
    same(level("default") + "|" + level("boot"), "cronie dbus netmount|", "what was taken out is off, what was switched off is back");
    same(file("/etc/a.conf") + std::to_string(st.st_mode & 0777) + file("/etc/b"), "before\n" + std::to_string(0640) + "b", "the file from before is back, mode included");
    same(file(kernel_config_file) + file("/etc/hostname"), "(none)aludel\n", "our own file goes; without [host] the name stays");
    put("/etc/b", "changed");
    p = make("[files]\n");
    same(file("/etc/b") + std::to_string(p.notes.size()), "changed1", "a file somebody changed is not taken away");
    same(level("default"), "cronie dbus netmount", "without [services] they are left alone");
    make("[files]\n/etc/new \"n\"\n"), make("[files]\n");
    same(file("/etc/new"), "(none)", "a file that was not there before goes");
    make("[services]\n");
    same(level("default"), "cronie netmount", "an empty section means none of them");
    // a link in the place of a file
    put("/etc/real", "real"), link_to("real", (root + "/etc/issue").c_str());
    make("[files]\n/etc/issue \"mine\"\n");
    same(file("/etc/real") + link_target(root + "/etc/issue"), "real", "the file behind a link is not touched");
    make("[files]\n");
    same(link_target(root + "/etc/issue"), "real", "the link comes back");
    // in two runlevels at once, and out of one of them
    make("[services]\nboot dbus\ndefault dbus sshd\n");
    same(level("boot") + "|" + level("default"), "dbus|cronie dbus netmount sshd", "a service in two runlevels");
    same(std::to_string(plan_host(host_now(root), root).any()), "0", "and it stays there when the present is described");
    make("[services]\ndefault dbus sshd\n");
    same(level("boot") + "|" + level("default"), "|cronie dbus netmount sshd", "only the runlevels that are named");
    make("[services]\n");
    same(host("[services]\nboot dbus\ndefault dbus\noff dbus\n").text() + host("[services]\noff dbus\nboot dbus\n").text(), "\n[services]\noff dbus\n\n[services]\nboot dbus\n", "off means everywhere");
    // users
    same(commands(plan_host(host("[users]\nola wheel video\n"), root)), "usermod -a -G video ola; ", "only the group that is missing");
    make("[users]\nola wheel audio\n");
    p = plan_host(host("[users]\nola wheel shell:/bin/sh uid:7\n"), root);
    same(commands(p) + std::to_string(p.notes.size()), "usermod -s /bin/sh ola; gpasswd -d ola audio; 1", "out of a group; the number is not changed");
    same(std::to_string(plan_host(host("[users]\n"), root).notes.size()), "1", "a user is never removed");
    p = plan_host(host("[services]\ndefault nope\n[users]\nola nope shell:/bin/nope\n[host]\ntimezone No/Where\n"), root);
    same(join(p.missing, ", "), "time zone No/Where, service nope, group nope (for ola), shell /bin/nope (for ola)", "what is missing is said");
    // no GRUB: DYBBUK reads the arguments from here
    std::string menu = file("/etc/default/grub");
    unlink((root + "/etc/default/grub").c_str());
    p = plan_host(host("[boot]\nargs quiet loglevel=3\n"), root), carry_out(p, root);
    same(file("/etc/kernel/cmdline") + join(p.missing), "quiet loglevel=3\n", "arguments without GRUB");
    same(std::to_string(plan_host(host("[boot]\nargs quiet loglevel=3\n"), root).any()), "0", "and nothing to do the second time");
    same(join(plan_host(host("[boot]\nargs quiet loglevel=3\ntimeout 2\n"), root).missing), "GRUB, for the timeout in [boot]", "the timeout is GRUB's");
    put("/etc/default/grub", menu);
    // half way through something fails: all of it is taken back
    make_dirs(root + "/etc/dir"), put("/etc/dir/x", "x"), put("/etc/c", "old");
    try {
        HostPlan q = plan_host(host("[files]\n/etc/c \"new\"\n"), root);
        q.files.push_back({"/etc/c/d", std::nullopt, "x"});
        carry_out(q, root);
        same("went through", "failed", "a file below a file");
    } catch (const std::exception&) {
        same(file("/etc/c"), "old", "taken back after a failure");
    }
    // the present, as a description
    put("/usr/share/openrc/runlevels/default/netmount", ""), put("/usr/share/openrc/runlevels/default/local", ""), put("/etc/init.d/local", "");
    auto now = host_now(root);
    same(now.text(), "\n[host]\nname aludel\ntimezone Europe/Warsaw\nlocale pl_PL.UTF-8 C.UTF-8\nkeymap pl\n\n[services]\ndefault cronie\noff local\n\n[users]\nola audio wheel shell:/bin/bash uid:1000\n", "what the computer is like now");
    same(std::to_string(plan_host(now, root).any()), "0", "describing the present changes nothing");
    remove_tree(root);
    std::printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
