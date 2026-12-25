#pragma once
#include "util.hpp"

#include <functional>
#include <sys/stat.h>
#include <sys/types.h>

namespace rp {
using Env = StrMap<std::string>;

// ---- processes ---------------------------------------------------------------
struct Spawn {
    std::vector<std::string> argv;
    const Env* env = nullptr; // null: our own environment
    std::string cwd;
    int in = -1;              // -1: /dev/null, 0: our own input
    int out = -1, err = -1;   // -1: ours
    std::vector<std::pair<int, int>> fds; // our descriptor -> number in the child
    bool drop = false;        // run as uid/gid below
    uid_t uid = 0;
    gid_t gid = 0;
    std::vector<gid_t> groups;
    bool net = false, ipc = false, pid = false; // own namespace, where the system allows it
    int nice = 0;
};
pid_t spawn(const Spawn& s); // throws when it cannot fork
int wait_for(pid_t p);       // exit status; 128+n after signal n
int run(const Spawn& s);
int run(std::vector<std::string> argv);
struct Captured {
    int status;
    std::string out;
};
Captured capture(Spawn s);
bool in_path(sv program);
// SIGINT and SIGTERM end the running children and set this.
bool interrupted();
void handle_signals();

// ---- files -------------------------------------------------------------------
void write_file(const std::string& path, sv data, mode_t mode = 0644); // replaces it in one step
void append_file(const std::string& path, sv data);
void make_dirs(const std::string& path, mode_t mode = 0755);
void remove_tree(const std::string& path);
bool exists(const std::string& path); // a dangling link exists too
std::vector<std::string> list_all(const std::string& path); // dotfiles included, sorted
std::string link_target(const std::string& path);
std::string dir_name(const std::string& path);
std::string base_name(const std::string& path);
std::string real_path(const std::string& path); // empty when there is none
// Copies data, owner, mode, times and extended attributes to a new file.
void clone_file(const std::string& from, const std::string& to, const struct stat& st);
void copy_xattrs(const std::string& from, const std::string& to);
// Depth first, parents before children, names sorted. `f` gets the path below `top`, starting with '/'.
void walk_tree(const std::string& top, const std::function<void(const std::string&, const struct stat&)>& f);

// The same lock files Portage uses, so that the two never write at the same time.
class Lock {
public:
    Lock() = default;
    explicit Lock(const std::string& path, sv waiting_for = {});
    Lock(Lock&& o) noexcept : fd_(o.fd_), owner_(o.owner_) { o.fd_ = -1; }
    Lock& operator=(Lock&& o) noexcept;
    ~Lock() { release(); }
    void release();

private:
    int fd_ = -1, owner_ = 0;
};

std::string join(const std::vector<std::string>& v, sv sep = " ");
std::string squeeze(sv s); // words joined with single spaces
[[noreturn]] void fail(const std::string& message);
[[noreturn]] void fail_errno(const std::string& message);
} // namespace rp
