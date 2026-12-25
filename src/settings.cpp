// What programs keep in a home directory: copied for the way back, without the documents beside it and without what can be
// fetched or made again. The files share their data with the originals where the file system can do that.
#include "extras.hpp"

#include <algorithm>
#include <atomic>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <mutex>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <thread>
#include <unistd.h>

namespace rp {
namespace {
const std::set<std::string, std::less<>> skipped = {
    // caches
    ".cache", "cache", "Cache", "Caches", "Code Cache", "CachedData", "CacheStorage", "Cache_Data", "GPUCache", "ShaderCache", "GrShaderCache", "GraphiteDawnCache", "DawnCache",
    "DawnGraphiteCache", "DawnWebGPUCache", "Service Worker", "component_crx_cache", "extensions_crx_cache", "blob_storage", "Crashpad", "Crash Reports", "cache2", "startupCache", "shader-cache", "thumbnails", ".thumbnails", "__pycache__",
    // things installed there, games, containers
    "node_modules", "Trash", "Steam", ".steam", "containers", "flatpak", "waydroid", "umu", "runners", "icons", ".icons", "themes", ".themes", "fonts", ".fonts", "wallpapers", "pnpm", "pipx", "uv", "virtualenvs",
    ".cargo", ".rustup", ".npm", ".nvm", ".bun", ".gradle", ".m2", ".pyenv", ".rbenv", ".gem", ".nuget", ".dotnet", ".conda", ".virtualenvs", ".wine", ".ollama", ".android", ".vagrant.d", ".minikube", ".ccache"};
constexpr size_t most = 20000; // files of one program; more than that is not settings

struct HomeFile {
    std::string path; // below the home directory
    struct stat st;
};
// All below `rel`, itself first; false when there are too many.
bool collect(const std::string& home, const std::string& rel, std::vector<HomeFile>& out) {
    std::vector<std::string> todo{rel};
    while (!todo.empty()) {
        std::string p = std::move(todo.back());
        todo.pop_back();
        HomeFile e{p, {}};
        if (lstat((home + "/" + p).c_str(), &e.st)) continue;
        bool dir = S_ISDIR(e.st.st_mode);
        if (!dir && !S_ISREG(e.st.st_mode) && !S_ISLNK(e.st.st_mode)) continue;
        if (dir && p != rel && !access((home + "/" + p + "/CACHEDIR.TAG").c_str(), F_OK)) continue;
        out.push_back(std::move(e));
        if (out.size() > most) return false;
        if (!dir) continue;
        DIR* d = opendir((home + "/" + p).c_str());
        if (!d) continue;
        while (auto* x = readdir(d))
            if (sv n = x->d_name; n != "." && n != ".." && !skipped.contains(n)) todo.push_back(p + "/" + std::string(n));
        closedir(d);
    }
    return true;
}
void attributes(const std::string& from, const std::string& to, const struct stat& st) {
    lchown(to.c_str(), st.st_uid, st.st_gid) == 0 || errno == EPERM || (fail_errno(to), true);
    char names[4096], value[65536];
    ssize_t n = llistxattr(from.c_str(), names, sizeof names);
    for (ssize_t i = 0; i < n; i += ssize_t(sv(names + i).size()) + 1)
        if (ssize_t k = lgetxattr(from.c_str(), names + i, value, sizeof value); k >= 0) lsetxattr(to.c_str(), names + i, value, size_t(k), 0);
    if (!S_ISLNK(st.st_mode)) chmod(to.c_str(), st.st_mode & 07777);
    timespec t[2] = {st.st_atim, st.st_mtim};
    utimensat(AT_FDCWD, to.c_str(), t, AT_SYMLINK_NOFOLLOW);
}
void copy_file(const std::string& from, const std::string& to) {
    int a = open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (a < 0) fail_errno(from);
    int b = open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    bool ok = b >= 0;
    if (ok && ioctl(b, FICLONE, a)) {
        char buf[1 << 16];
        for (ssize_t n; ok && (n = read(a, buf, sizeof buf)) != 0;) ok = n > 0 && write(b, buf, size_t(n)) == n;
    }
    int e = errno;
    close(a);
    if (b >= 0) close(b);
    errno = e;
    if (!ok) fail_errno(to);
}
void copy_all(const std::string& from, const std::string& to, const std::vector<HomeFile>& v) {
    for (auto& e : v) {
        std::string s = from + "/" + e.path, d = to + "/" + e.path;
        if (S_ISDIR(e.st.st_mode)) {
            if (mkdir(d.c_str(), 0700)) fail_errno(d);
            continue;
        }
        if (S_ISLNK(e.st.st_mode)) {
            if (symlink(link_target(s).c_str(), d.c_str())) fail_errno(d);
        } else copy_file(s, d);
        attributes(s, d, e.st);
    }
    for (size_t i = v.size(); i-- > 0;) // directories last: what is made in them changes their times
        if (S_ISDIR(v[i].st.st_mode)) attributes(from + "/" + v[i].path, to + "/" + v[i].path, v[i].st);
}
} // namespace

std::vector<std::string> keep_settings(const std::string& from, const std::string& to) {
    // Each program by itself; .config and the like only hold them.
    std::vector<std::string> programs, holders;
    std::function<void(const std::string&)> look = [&](const std::string& rel) {
        for (auto& n : list_all(rel.empty() ? from : from + "/" + rel)) {
            if (skipped.contains(n) || (rel.empty() && n[0] != '.')) continue;
            std::string p = rel.empty() ? n : rel + "/" + n;
            struct stat st;
            if ((p == ".config" || p == ".local" || p == ".local/share" || p == ".local/state") && !lstat((from + "/" + p).c_str(), &st) && S_ISDIR(st.st_mode)) holders.push_back(p), look(p);
            else programs.push_back(p);
        }
    };
    look("");
    if (mkdir(to.c_str(), 0700) && errno != EEXIST) fail_errno(to);
    for (auto& h : holders)
        if (mkdir((to + "/" + h).c_str(), 0700)) fail_errno(to + "/" + h);
    std::vector<std::string> left;
    std::string error;
    std::mutex m;
    std::atomic<size_t> next{0};
    {
        std::vector<std::jthread> t;
        for (unsigned k = 0; k < std::clamp(std::thread::hardware_concurrency() / 2, 1u, 6u); ++k)
            t.emplace_back([&] {
                for (size_t i; (i = next++) < programs.size();) try {
                        std::vector<HomeFile> v;
                        if (collect(from, programs[i], v)) copy_all(from, to, v);
                        else {
                            std::lock_guard g(m);
                            left.push_back(programs[i]);
                        }
                    } catch (const std::exception& e) {
                        std::lock_guard g(m);
                        error = e.what();
                        next = programs.size();
                    }
            });
    }
    if (!error.empty()) fail(error);
    holders.insert(holders.begin(), "");
    for (size_t i = holders.size(); i-- > 0;) {
        struct stat st;
        std::string s = holders[i].empty() ? "" : "/" + holders[i];
        if (!lstat((from + s).c_str(), &st)) attributes(from + s, to + s, st);
    }
    std::sort(left.begin(), left.end());
    return left;
}
} // namespace rp
