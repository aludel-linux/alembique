// "alm try": installs into a layer above the system, starts a shell there, and forgets everything afterwards - unless it
// is to be kept; then the packages that were built are installed for real.
#include "extras.hpp"

#include "commands.hpp"

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <pwd.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

namespace rp {
namespace {
const char* const usage = R"(alm try [options] PACKAGE... [-- COMMAND...]
Installs the packages, and what they need, into a layer above the system. Then a shell opens in which they are there, or
the command runs. Afterwards they are gone, or installed for good, as you say.
  aur:NAME       a recipe from the AUR
  --keep         keep it without asking       --forget   forget it without asking
  --home         forget what is written to the home directories, too (else they are the real ones)
  -v, -j N, --usepkg, --getbinpkg, --autounmask-continue ...    as for installing
The kernel is the same one: modules, sysctl and hardware are not kept apart. No services are started.
)";
bool overlay(const std::string& lower, const std::string& at, const std::string& store, std::string name) {
    std::replace(name.begin(), name.end(), '/', '_');
    std::string up = store + "/upper" + name, work = store + "/work" + name;
    make_dirs(up), make_dirs(work);
    struct stat st;
    if (!stat(lower.c_str(), &st)) { // the layer starts with the rights of what it covers
        chmod(up.c_str(), st.st_mode & 07777);
        if (chown(up.c_str(), st.st_uid, st.st_gid)) {}
    }
    std::string o = "lowerdir=" + lower + ",upperdir=" + up + ",workdir=" + work;
    // In a user namespace (a container) the kernel mounts the plain kind, too, but cannot mark directories in it: a new
    // one then cannot be renamed next to old ones, which is how installed packages are recorded.
    bool first = !read_file("/proc/self/uid_map").value_or("").ends_with(" 4294967295\n");
    for (bool user : {first, !first})
        if (!mount("overlay", at.c_str(), "overlay", 0, (user ? o + ",userxattr" : o).c_str())) return true;
    return false;
}
[[noreturn]] void broken(const std::string& s) {
    std::fprintf(stderr, "alm try: %s: %s\n", s.c_str(), std::strerror(errno));
    _exit(125);
}
int status(pid_t p) {
    int st = 0;
    while (waitpid(p, &st, 0) < 0)
        if (errno != EINTR) return 127;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
// Writes the recipe, lets it be read, and accepts it by name. `names` gets its full name in place of the short one.
bool from_aur(const std::string& name, std::vector<std::string>& names, const std::string& note, bool trial) {
    unlink(note.c_str());
    setenv("ALM_AUR_WROTE", note.c_str(), 1);
    Spawn s;
    s.argv = {real_path("/proc/self/exe"), "aur", name};
    s.in = 0;
    int r = run(s);
    unsetenv("ALM_AUR_WROTE");
    std::vector<std::string> lines;
    each_line(read_file(note).value_or(""), [&](sv l) { lines.emplace_back(l); }); // category/name::repository, keyword or nothing, ebuild
    if (r || lines.size() < 3) return false;
    if (trial && isatty(0)) {
        for (;;) {
            std::fprintf(stderr, "\nNobody has checked this recipe, and parts of it run as root. Build it? [y/N, v shows it] ");
            std::string l;
            for (int c; (c = std::getchar()) != EOF && c != '\n';) l += char(std::tolower(c));
            if (l == "y" || l == "yes") break;
            if (l != "v") return false;
            const char* pager = getenv("PAGER");
            Spawn show;
            show.argv = {"/bin/sh", "-c", std::string(pager && *pager ? pager : "less") + " \"$1\"", "sh", lines[2]};
            show.in = 0;
            run(show);
        }
    }
    if (!lines[1].empty()) {
        std::string f = "/etc/portage/package.accept_keywords", line = lines[0] + " " + lines[1];
        if (!exists(f)) make_dirs(f);
        if (is_dir(f)) f += "/alm-try";
        auto old = read_file(f).value_or("");
        if (("\n" + old + "\n").find("\n" + line + "\n") == std::string::npos) append_file(f, (old.empty() || old.ends_with("\n") ? "" : "\n") + line + "\n");
        if (!trial) std::fprintf(stderr, " * %s: added \"%s\"\n", f.c_str(), line.c_str());
    }
    for (auto& n : names)
        if (n == name) n = lines[0];
    return true;
}
} // namespace

int try_command(const std::vector<std::string>& args) {
    std::vector<std::string> options, names, aur, command;
    bool keep = false, forget = false, home = false;
    for (size_t i = 0; i < args.size(); ++i) {
        auto& x = args[i];
        if (x == "--") {
            command.assign(args.begin() + long(i) + 1, args.end());
            break;
        }
        if (x == "-h" || x == "--help") return std::fputs(usage, stdout), 0;
        if (x == "--keep") keep = true;
        else if (x == "--forget") forget = true;
        else if (x == "--home") home = true;
        else if (x.starts_with("aur:")) aur.push_back(x.substr(4)), names.push_back(x.substr(4));
        else if (x.empty()) fail("an empty name");
        else if (x[0] == '-' || (x.find_first_not_of("0123456789.") == std::string::npos && !options.empty())) options.push_back(x);
        else if (x[0] == '@') fail("one package or a few can be tried, not a set");
        else names.push_back(x);
    }
    if (names.empty()) return std::fputs(usage, stderr), 2;
    if (geteuid()) fail("only root can do this");
    if (getenv("ALM_TRY")) fail("this is a trial already");
    Config cfg("");
    // The layer is on the disk, builds are big.
    std::string base = cfg.get("ALM_TRY_DIR", cfg.get("PORTAGE_TMPDIR", "/var/tmp"));
    make_dirs(base);
    std::string t = base + "/alm-try.XXXXXX";
    if (!mkdtemp(t.data())) fail_errno("cannot make a directory in " + base);
    struct Clean {
        std::string dir;
        ~Clean() { remove_tree(dir); }
    } clean{t};
    chmod(t.c_str(), 0700);
    std::string store = real_path(t), self = real_path("/proc/self/exe");
    make_dirs(store + "/packages"), make_dirs(store + "/root");
    std::string user = getenv("SUDO_USER") ? getenv("SUDO_USER") : getenv("DOAS_USER") ? getenv("DOAS_USER") : "";

    std::fflush(stdout), std::fflush(stderr);
    pid_t outer = fork();
    if (outer < 0) fail_errno("fork");
    if (!outer) {
        if (unshare(CLONE_NEWNS | CLONE_NEWPID)) broken("no namespaces");
        pid_t p = fork();
        if (p < 0) broken("fork");
        if (p) {
            signal(SIGINT, SIG_IGN), signal(SIGQUIT, SIG_IGN);
            _exit(status(p));
        }
        auto in = [&]() -> int {
            if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr)) broken("mount");
            auto mounts = read_mounts(read_file("/proc/self/mountinfo").value_or(""));
            std::string root = store + "/root";
            if (!overlay("/", root, store, "")) broken("no overlay above the system in " + base + "; ALM_TRY_DIR can name a directory elsewhere");
            // Places of their own: parts of the system get a layer, the rest is the real thing.
            std::set<std::string> done{"/"};
            for (auto& m : mounts) {
                if (m.at == "/" || m.at.starts_with(store) || !done.insert(m.at).second) continue;
                bool below = std::any_of(done.begin(), done.end(), [&](auto& d) { return d != "/" && d != m.at && m.at.starts_with(d + "/") && d[0] == '/' && (d == "/proc" || d == "/sys" || d == "/dev" || d == "/run" || d == "/tmp"); });
                if (below) continue;
                std::string to = root + m.at;
                bool system = false;
                for (const char* s : {"/usr", "/etc", "/opt", "/var", "/boot", "/lib", "/lib64", "/bin", "/sbin", "/srv"}) system = system || m.at == s || m.at.starts_with(std::string(s) + "/");
                struct stat st;
                if (stat(m.at.c_str(), &st)) continue;
                bool special = m.type == "proc" || m.type == "sysfs" || m.type == "devtmpfs" || m.type == "tmpfs" || m.type == "cgroup2";
                if (m.at == "/proc") {
                    if (mount("proc", to.c_str(), "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, nullptr) && mount("/proc", to.c_str(), nullptr, MS_BIND | MS_REC, nullptr)) broken("/proc");
                } else if (system && !special && S_ISDIR(st.st_mode)) {
                    if (!overlay(m.at, to, store, m.at)) broken("no layer above " + m.at);
                } else if (mount(m.at.c_str(), to.c_str(), nullptr, MS_BIND | MS_REC, nullptr)) {
                    std::fprintf(stderr, " * %s is not there in the trial: %s\n", m.at.c_str(), std::strerror(errno));
                }
            }
            for (const char* d : {"/home", "/root"}) {
                bool own = done.contains(d), hide = home;
                std::string to = root + d;
                if (!is_dir(d)) continue;
                if (hide && own && !overlay(d, to, store, std::string("/own") + d)) broken(std::string("no layer above ") + d);
                if (!hide && !own && mount(d, to.c_str(), nullptr, MS_BIND | MS_REC, nullptr)) broken(d);
            }
            make_dirs(root + "/run/alm-try");
            if (mount((store + "/packages").c_str(), (root + "/run/alm-try").c_str(), nullptr, MS_BIND, nullptr)) broken("/run/alm-try");
            if (chdir(root.c_str())) broken("chdir");
            if (syscall(SYS_pivot_root, ".", ".")) broken("pivot_root");
            if (umount2(".", MNT_DETACH)) broken("umount");
            if (chdir("/")) broken("chdir");
            setenv("ALM_TRY", "1", 1);
            setenv("PKGDIR", "/run/alm-try", 1);
            auto rp_ = [&](std::vector<std::string> v) {
                Spawn s;
                s.argv = {self};
                s.argv.insert(s.argv.end(), v.begin(), v.end());
                s.in = 0;
                return run(s);
            };
            for (auto& a : aur)
                if (!from_aur(a, names, "/run/alm-try/wrote", true)) return 124;
            std::vector<std::string> v{"--buildpkg", "--oneshot"};
            v.insert(v.end(), options.begin(), options.end());
            v.insert(v.end(), names.begin(), names.end());
            if (rp_(v)) return 124;
            unsetenv("PKGDIR");
            const char* sh = getenv("SHELL");
            struct passwd* pw = user.empty() ? nullptr : getpwnam(user.c_str());
            if (command.empty()) {
                std::fprintf(stderr, "\n>>> %s: here to be tried. Leave the shell (exit, or Control-D) to end the trial.\n", join(names).c_str());
                command = {pw && *pw->pw_shell ? pw->pw_shell : sh ? sh : "/bin/bash"};
                setenv("PS1", "(trial) \\w \\$ ", 1);
            }
            Spawn s;
            // Programs are tried by the one who called sudo, not by root.
            if (pw) {
                s.argv = {"runuser", "-u", user, "--"};
                if (!in_path("runuser")) s.argv = {"setpriv", "--reuid=" + std::to_string(pw->pw_uid), "--regid=" + std::to_string(pw->pw_gid), "--init-groups", "--"};
                setenv("HOME", pw->pw_dir, 1), setenv("USER", pw->pw_name, 1), setenv("LOGNAME", pw->pw_name, 1);
                std::string run_dir = "/run/user/" + std::to_string(pw->pw_uid);
                if (is_dir(run_dir)) setenv("XDG_RUNTIME_DIR", run_dir.c_str(), 0);
            }
            s.argv.insert(s.argv.end(), command.begin(), command.end());
            s.in = 0;
            int r = run(s);
            return r == 124 || r == 125 ? 1 : r;
        };
        try {
            _exit(in());
        } catch (const std::exception& e) {
            std::fprintf(stderr, "alm try: %s\n", e.what());
            _exit(125);
        }
    }
    signal(SIGINT, SIG_IGN);
    int r = status(outer);
    signal(SIGINT, SIG_DFL);
    if (r == 124 || r == 125) return std::fputs(r == 124 ? "\nIt could not be installed; the system is as it was.\n" : "", stderr), 1;
    size_t n = 0;
    walk_tree(store + "/packages", [&](const std::string& p, const struct stat&) { n += p.ends_with(".gpkg.tar") || p.ends_with(".tbz2") || p.ends_with(".xpak"); });
    if (!keep && !forget) {
        if (!isatty(0)) forget = true;
        else {
            std::fprintf(stderr, "\n%s: %zu new packages, %s with all that was written. Keep them? [y/N] ", join(names).c_str(), n, human(disk_usage(store)).c_str());
            std::string l;
            for (int c; (c = std::getchar()) != EOF && c != '\n';) l += char(std::tolower(c));
            keep = l == "y" || l == "yes";
        }
    }
    if (!keep) return std::fputs(">>> Forgotten; the system is as it was.\n", stderr), r;
    // Installed the usual way, from what was built: configuration files, old versions and the world file are looked after.
    for (auto& a : aur)
        if (!from_aur(a, names, store + "/wrote", false)) return 1;
    setenv("PKGDIR", (store + "/packages").c_str(), 1);
    std::vector<std::string> v{self, "--usepkg"};
    v.insert(v.end(), options.begin(), options.end());
    v.insert(v.end(), names.begin(), names.end());
    int k = run(v);
    return k ? k : r;
}
} // namespace rp
