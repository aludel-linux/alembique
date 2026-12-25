#include "sys.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <grp.h>
#include <linux/fs.h>
#include <mutex>
#include <net/if.h>
#include <sched.h>
#include <set>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

extern char** environ;

namespace rp {
void fail(const std::string& m) { throw std::runtime_error(m); }
void fail_errno(const std::string& m) { throw std::runtime_error(m + ": " + std::strerror(errno)); }

std::string join(const std::vector<std::string>& v, sv sep) {
    std::string r;
    for (auto& s : v) {
        if (!r.empty()) r += sep;
        r += s;
    }
    return r;
}
std::string squeeze(sv s) {
    std::string r;
    each_word(s, [&](sv w) {
        if (!r.empty()) r += ' ';
        r += w;
    });
    return r;
}

// ---- processes ---------------------------------------------------------------
static std::atomic<int> got_signal{0};
static constexpr int max_children = 256;
static std::atomic<pid_t> children[max_children]; // process groups to end with us

static void on_signal(int n) {
    if (got_signal.exchange(n) && n == SIGINT) _exit(130);
    for (auto& c : children)
        if (pid_t p = c.load(); p > 0) kill(-p, SIGTERM) && kill(p, SIGTERM);
}
bool interrupted() { return got_signal.load() != 0; }
void handle_signals() {
    struct sigaction a = {};
    a.sa_handler = on_signal;
    sigaction(SIGINT, &a, nullptr);
    sigaction(SIGTERM, &a, nullptr);
    sigaction(SIGHUP, &a, nullptr);
    signal(SIGPIPE, SIG_IGN);
}

static void loopback_up() {
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    struct ifreq r = {};
    std::strcpy(r.ifr_name, "lo");
    if (!ioctl(s, SIOCGIFFLAGS, &r)) {
        r.ifr_flags |= IFF_UP | IFF_RUNNING;
        ioctl(s, SIOCSIFFLAGS, &r);
    }
    close(s);
}

// Which namespaces this system lets us make; a private /proc has to come with a private pid space.
static int usable_namespaces() {
    static const int flags = [] {
        auto test = [](int f, bool proc) {
            pid_t p = fork();
            if (p < 0) return false;
            if (!p) {
                if (unshare(f)) _exit(1);
                if (proc) {
                    pid_t q = fork();
                    if (q < 0) _exit(1);
                    if (!q) {
                        mount(nullptr, "/", nullptr, MS_REC | MS_SLAVE, nullptr);
                        _exit(mount("proc", "/proc", "proc", MS_NOSUID | MS_NOEXEC | MS_NODEV, nullptr) ? 1 : 0);
                    }
                    int st = 0;
                    waitpid(q, &st, 0);
                    _exit(st ? 1 : 0);
                }
                _exit(0);
            }
            int st = 1;
            while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
            return st == 0;
        };
        int r = 0;
        if (test(CLONE_NEWNET, false)) r |= CLONE_NEWNET;
        if (test(CLONE_NEWIPC, false)) r |= CLONE_NEWIPC;
        if (test(CLONE_NEWPID | CLONE_NEWNS, true)) r |= CLONE_NEWPID | CLONE_NEWNS;
        return r;
    }();
    return flags;
}

static std::string find_program(const std::string& name, const char* path) {
    if (name.find('/') != std::string::npos) return name;
    sv p = path ? path : "/usr/sbin:/usr/bin:/sbin:/bin";
    while (true) {
        size_t c = p.find(':');
        std::string f = std::string(p.substr(0, c)) + "/" + name;
        if (!access(f.c_str(), X_OK) && !is_dir(f)) return f;
        if (c == sv::npos) return {};
        p.remove_prefix(c + 1);
    }
}
bool in_path(sv program) { return !find_program(std::string(program), getenv("PATH")).empty(); }

pid_t spawn(const Spawn& s) {
    // All memory is prepared here: after fork a threaded program may only make system calls.
    std::vector<char*> argv, envp;
    for (auto& a : s.argv) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    std::vector<std::string> store;
    if (s.env) {
        for (auto& [k, v] : *s.env) store.push_back(k + "=" + v);
        for (auto& e : store) envp.push_back(e.data());
        envp.push_back(nullptr);
    }
    const char* path = getenv("PATH");
    if (s.env)
        if (auto it = s.env->find(sv("PATH")); it != s.env->end()) path = it->second.c_str();
    std::string program = find_program(s.argv.at(0), path);
    if (program.empty()) program = s.argv[0];
    int ns = 0;
    if (s.net || s.ipc || s.pid) {
        ns = usable_namespaces();
        if (!s.net) ns &= ~CLONE_NEWNET;
        if (!s.ipc) ns &= ~CLONE_NEWIPC;
        if (!s.pid) ns &= ~(CLONE_NEWPID | CLONE_NEWNS);
    }
    pid_t p = fork();
    if (p < 0) fail_errno("fork");
    if (p) {
        if (s.in != 0) setpgid(p, p); // as below: out of the terminal's group it could not read an answer
        for (auto& c : children) {
            pid_t none = 0;
            if (c.compare_exchange_strong(none, p)) break;
        }
        if (interrupted()) kill(s.in != 0 ? -p : p, SIGTERM);
        return p;
    }
    // A group of its own unless it reads our terminal.
    if (s.in != 0) setpgid(0, 0);
    signal(SIGINT, SIG_DFL);
    signal(SIGTERM, SIG_DFL);
    signal(SIGHUP, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
    if (ns & ~CLONE_NEWPID) {
        if (!unshare(ns) && (ns & CLONE_NEWNET)) loopback_up();
    }
    if (ns & CLONE_NEWPID) {
        pid_t q = fork();
        if (q < 0) _exit(126);
        if (q) { // stay outside and pass the result on
            int st = 0;
            while (waitpid(q, &st, 0) < 0 && errno == EINTR) {}
            _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st));
        }
        mount(nullptr, "/", nullptr, MS_REC | MS_SLAVE, nullptr);
        mount("proc", "/proc", "proc", MS_NOSUID | MS_NOEXEC | MS_NODEV, nullptr);
    }
    if (s.nice) setpriority(PRIO_PROCESS, 0, s.nice);
    if (s.in < 0) {
        int n = open("/dev/null", O_RDONLY);
        dup2(n, 0);
        if (n > 2) close(n);
    } else if (s.in > 0) {
        dup2(s.in, 0);
    }
    if (s.out >= 0) dup2(s.out, 1);
    if (s.err >= 0) dup2(s.err, 2);
    else if (s.out >= 0) dup2(s.out, 2);
    for (auto [from, to] : s.fds) {
        if (from == to) fcntl(to, F_SETFD, 0);
        else dup2(from, to);
    }
    if (s.drop) {
        if (setgroups(s.groups.size(), s.groups.data()) || setgid(s.gid) || setuid(s.uid)) _exit(126);
    }
    if (!s.cwd.empty() && chdir(s.cwd.c_str())) _exit(126);
    execve(program.c_str(), argv.data(), s.env ? envp.data() : environ);
    _exit(127);
}
int wait_for(pid_t p) {
    int st = 0;
    while (waitpid(p, &st, 0) < 0)
        if (errno != EINTR) return 127;
    for (auto& c : children) {
        pid_t e = p;
        if (c.compare_exchange_strong(e, 0)) break;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
int run(const Spawn& s) { return wait_for(spawn(s)); }
int run(std::vector<std::string> argv) {
    Spawn s;
    s.argv = std::move(argv);
    return run(s);
}
Captured capture(Spawn s) {
    int p[2];
    if (pipe2(p, O_CLOEXEC)) fail_errno("pipe");
    if (s.err < 0) s.err = 2;
    s.out = p[1];
    pid_t c = spawn(s);
    close(p[1]);
    Captured r;
    char buf[65536];
    for (;;) {
        ssize_t n = read(p[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        r.out.append(buf, n);
    }
    close(p[0]);
    r.status = wait_for(c);
    return r;
}

// ---- files -------------------------------------------------------------------
std::string dir_name(const std::string& p) {
    size_t s = p.rfind('/');
    return s == std::string::npos ? "." : s == 0 ? "/" : p.substr(0, s);
}
std::string base_name(const std::string& p) {
    size_t s = p.rfind('/');
    return s == std::string::npos ? p : p.substr(s + 1);
}
std::string real_path(const std::string& p) {
    char* r = realpath(p.c_str(), nullptr);
    if (!r) return {};
    std::string s = r;
    free(r);
    return s;
}
bool exists(const std::string& p) {
    struct stat st;
    return !lstat(p.c_str(), &st);
}
std::string link_target(const std::string& p) {
    char buf[4097];
    ssize_t n = readlink(p.c_str(), buf, sizeof buf);
    return n < 0 ? std::string() : std::string(buf, n);
}
std::vector<std::string> list_all(const std::string& path) {
    std::vector<std::string> r;
    if (DIR* d = opendir(path.c_str())) {
        while (auto* e = readdir(d))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) r.emplace_back(e->d_name);
        closedir(d);
    }
    std::sort(r.begin(), r.end());
    return r;
}
void make_dirs(const std::string& path, mode_t mode) {
    if (path.empty() || is_dir(path)) return;
    make_dirs(dir_name(path), 0755);
    if (mkdir(path.c_str(), mode) && errno != EEXIST) fail_errno("cannot create " + path);
    chmod(path.c_str(), mode);
}
void remove_tree(const std::string& path) {
    std::error_code e;
    std::filesystem::remove_all(path, e);
    if (!e) return;
    // A directory without write permission stops it for an ordinary user: open those and try again.
    walk_tree(path, [&](const std::string& p, const struct stat& st) {
        if (S_ISDIR(st.st_mode)) chmod((path + p).c_str(), 0700);
    });
    std::filesystem::remove_all(path, e);
    if (e) fail("cannot remove " + path + ": " + e.message());
}
static void write_all(int fd, sv d, const std::string& path) {
    while (!d.empty()) {
        ssize_t n = write(fd, d.data(), d.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fail_errno("cannot write " + path);
        d.remove_prefix(n);
    }
}
void write_file(const std::string& path, sv data, mode_t mode) {
    static std::atomic<unsigned> serial;
    std::string tmp = path + ".alm-new-" + std::to_string(getpid()) + "-" + std::to_string(serial++);
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode);
    if (fd < 0) fail_errno("cannot write " + path);
    fchmod(fd, mode);
    struct stat st;
    if (!stat(path.c_str(), &st) && geteuid() == 0) [[maybe_unused]] int r = fchown(fd, st.st_uid, st.st_gid);
    write_all(fd, data, tmp);
    if (close(fd)) fail_errno("cannot write " + path);
    if (!rename(tmp.c_str(), path.c_str())) return;
    int why = errno;
    unlink(tmp.c_str());
    if (why == EBUSY && !stat(path.c_str(), &st) && S_ISREG(st.st_mode)) { // a mount of its own, as containers have for /etc/hostname
        fd = open(path.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC);
        if (fd < 0) fail_errno("cannot write " + path);
        write_all(fd, data, path);
        if (close(fd)) fail_errno("cannot write " + path);
        return;
    }
    errno = why;
    fail_errno("cannot replace " + path);
}
void append_file(const std::string& path, sv data) {
    int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) fail_errno("cannot write " + path);
    write_all(fd, data, path);
    close(fd);
}
void copy_xattrs(const std::string& from, const std::string& to) {
    ssize_t n = llistxattr(from.c_str(), nullptr, 0);
    if (n <= 0) return;
    std::string names(n, 0);
    n = llistxattr(from.c_str(), names.data(), names.size());
    for (size_t i = 0; n > 0 && i < size_t(n);) {
        const char* k = names.data() + i;
        i += std::strlen(k) + 1;
        sv key = k;
        // Attributes that belong to the file system or the host rather than to the package.
        if (key.starts_with("btrfs.") || key.starts_with("bcachefs") || key.starts_with("security.selinux") ||
            key.starts_with("security.evm") || key.starts_with("security.ima") || key.starts_with("system.nfs4_acl") ||
            key.starts_with("trusted.overlay") || key.starts_with("user.overlay"))
            continue;
        ssize_t m = lgetxattr(from.c_str(), k, nullptr, 0);
        if (m < 0) continue;
        std::string v(m, 0);
        m = lgetxattr(from.c_str(), k, v.data(), v.size());
        if (m >= 0 && lsetxattr(to.c_str(), k, v.data(), m, 0) && errno != ENOTSUP && errno != EPERM)
            fail_errno("cannot set " + std::string(key) + " on " + to);
    }
}
void clone_file(const std::string& from, const std::string& to, const struct stat& st) {
    int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
    if (in < 0) fail_errno("cannot read " + from);
    unlink(to.c_str());
    int out = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out < 0) {
        int e = errno;
        close(in);
        errno = e;
        fail_errno("cannot create " + to);
    }
    bool ok = !ioctl(out, FICLONE, in);
    if (!ok) {
        ok = true;
        off_t left = st.st_size;
        while (left > 0) {
            ssize_t n = copy_file_range(in, nullptr, out, nullptr, left, 0);
            if (n <= 0) break;
            left -= n;
        }
        if (left > 0) { // not every pair of file systems can do that
            lseek(in, 0, SEEK_SET);
            lseek(out, 0, SEEK_SET);
            std::string buf(1 << 20, 0);
            for (;;) {
                ssize_t n = read(in, buf.data(), buf.size());
                if (n < 0 && errno == EINTR) continue;
                if (n < 0) ok = false;
                if (n <= 0) break;
                ssize_t w = 0;
                while (w < n) {
                    ssize_t m = write(out, buf.data() + w, n - w);
                    if (m <= 0) {
                        ok = false;
                        break;
                    }
                    w += m;
                }
                if (!ok) break;
            }
        }
    }
    int e = errno;
    if (ok && geteuid() == 0 && fchown(out, st.st_uid, st.st_gid)) ok = false, e = errno;
    if (ok && fchmod(out, st.st_mode & 07777)) ok = false, e = errno;
    close(in);
    if (close(out)) ok = false, e = errno;
    if (!ok) {
        unlink(to.c_str());
        errno = e;
        fail_errno("cannot copy " + from + " to " + to);
    }
    copy_xattrs(from, to);
    struct timespec t[2] = {st.st_atim, st.st_mtim};
    utimensat(AT_FDCWD, to.c_str(), t, 0);
}
void walk_tree(const std::string& top, const std::function<void(const std::string&, const struct stat&)>& f) {
    std::function<void(const std::string&)> go = [&](const std::string& rel) {
        for (auto& n : list_all(top + rel)) {
            std::string p = rel + "/" + n;
            struct stat st;
            if (lstat((top + p).c_str(), &st)) continue;
            f(p, st);
            if (S_ISDIR(st.st_mode)) go(p);
        }
    };
    go("");
}

Lock::Lock(const std::string& path, sv waiting_for) {
    // Whoever holds it may delete the file when done, so make sure ours is still the one on disk.
    for (;;) {
        fd_ = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0660);
        if (fd_ < 0) fail_errno("cannot open the lock " + path);
        owner_ = getpid();
        struct flock l = {};
        l.l_type = F_WRLCK;
        if (fcntl(fd_, F_OFD_SETLK, &l)) {
            if (!waiting_for.empty()) std::fprintf(stderr, ">>> Waiting for %s\n", std::string(waiting_for).c_str());
            while (fcntl(fd_, F_OFD_SETLKW, &l))
                if (errno != EINTR || interrupted()) {
                    release();
                    fail("interrupted while waiting for " + path);
                }
        }
        struct stat a, b;
        if (!fstat(fd_, &a) && !stat(path.c_str(), &b) && a.st_ino == b.st_ino && a.st_dev == b.st_dev) return;
        release();
    }
}
Lock& Lock::operator=(Lock&& o) noexcept {
    if (this != &o) {
        release();
        fd_ = o.fd_, owner_ = o.owner_;
        o.fd_ = -1;
    }
    return *this;
}
void Lock::release() {
    if (fd_ < 0) return;
    // A phase started by another thread meanwhile has a copy of the descriptor, and closing ours would leave the
    // lock with it until that phase ends. In such a child, in turn, the lock is not ours to give up.
    if (getpid() == owner_) {
        struct flock l = {};
        l.l_type = F_UNLCK;
        fcntl(fd_, F_OFD_SETLK, &l);
    }
    close(fd_);
    fd_ = -1;
}
} // namespace rp
