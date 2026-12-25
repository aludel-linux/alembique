#include "kernels.hpp"
#include "sys.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <future>
#include <regex>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <termios.h>
#include <unistd.h>

namespace rp::kernel {
namespace {
const char* const boot_dirs[] = {"/boot", "/efi", "/boot/efi", "/boot/EFI/Linux", "/efi/EFI/Linux", "/boot/efi/EFI/Linux"};
bool digit(char c) { return c >= '0' && c <= '9'; }
uint32_t le(const unsigned char* p, int n) {
    uint32_t v = 0;
    for (int i = n; i-- > 0;) v = v << 8 | p[i];
    return v;
}
uint64_t size_of(const std::string& f) {
    struct stat st;
    return lstat(f.c_str(), &st) ? 0 : uint64_t(st.st_size);
}
int64_t time_of(const std::string& f) {
    struct stat st;
    return stat(f.c_str(), &st) ? 0 : int64_t(st.st_mtime);
}
std::string stamp(int64_t t) {
    if (!t) return "";
    char b[16];
    std::time_t x = t;
    std::tm tm;
    localtime_r(&x, &tm);
    std::strftime(b, sizeof b, "%Y-%m-%d", &tm);
    return b;
}
} // namespace

uint64_t Kernel::size() const {
    uint64_t n = modules_size + tree_size;
    for (auto& f : files) n += f.size;
    return n;
}
std::string Kernel::state() const {
    if (running) return "running";
    if (release.empty()) return sources ? "not built" : "leftover";
    if (image.empty()) return modules.empty() && sources ? "not built" : "leftover";
    return bootable ? "ready" : "no modules";
}

// 6.18.9 < 6.18.10, 7.0-rc3 < 7.0 < 7.0-gentoo
int compare_releases(sv a, sv b) {
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        bool x = a.substr(std::min(i, a.size())).starts_with("-rc") || a.substr(std::min(i, a.size())).starts_with("_rc");
        bool y = b.substr(std::min(j, b.size())).starts_with("-rc") || b.substr(std::min(j, b.size())).starts_with("_rc");
        if (x != y) return x ? -1 : 1;
        if (i >= a.size() || j >= b.size()) return i < a.size() ? 1 : -1;
        if (digit(a[i]) && digit(b[j])) {
            size_t m = i, n = j;
            while (m < a.size() && digit(a[m])) ++m;
            while (n < b.size() && digit(b[n])) ++n;
            sv p = a.substr(i, m - i), q = b.substr(j, n - j);
            while (p.size() > 1 && p[0] == '0') p.remove_prefix(1);
            while (q.size() > 1 && q[0] == '0') q.remove_prefix(1);
            if (p.size() != q.size()) return p.size() < q.size() ? -1 : 1;
            if (int r = p.compare(q)) return r < 0 ? -1 : 1;
            i = m, j = n;
        } else {
            if (a[i] != b[j]) {
                if (digit(a[i]) != digit(b[j])) return digit(a[i]) ? 1 : -1;
                if ((a[i] == '.') != (b[j] == '.')) return a[i] == '.' ? 1 : -1; // 6.18.1 after 6.18-gentoo
                return static_cast<unsigned char>(a[i]) < static_cast<unsigned char>(b[j]) ? -1 : 1;
            }
            ++i, ++j;
        }
    }
    return 0;
}

std::string image_release(const std::string& file) {
    int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    std::string r;
    unsigned char h[4096];
    ssize_t n = pread(fd, h, sizeof h, 0);
    auto text = [&](off_t at, size_t most) {
        std::string s(most, '\0');
        ssize_t got = pread(fd, s.data(), most, at);
        s.resize(got > 0 ? size_t(got) : 0);
        return s.substr(0, s.find_first_of(sv(" \n\0", 3)));
    };
    if (n >= 0x210 && !std::memcmp(h + 0x202, "HdrS", 4)) {
        if (uint32_t at = le(h + 0x20e, 2)) r = text(off_t(at) + 0x200, 200);
    } else if (n >= 0x40 && h[0] == 'M' && h[1] == 'Z') {
        uint32_t pe = le(h + 0x3c, 4);
        unsigned char p[24];
        if (pread(fd, p, 24, pe) == 24 && !std::memcmp(p, "PE\0\0", 4)) {
            uint32_t count = le(p + 6, 2), at = pe + 24 + le(p + 20, 2);
            for (uint32_t i = 0; i < std::min(count, 96u); ++i) {
                unsigned char s[40];
                if (pread(fd, s, 40, off_t(at) + i * 40) != 40) break;
                if (!std::memcmp(s, ".uname\0", 7)) r = text(le(s + 20, 4), std::min<uint32_t>(le(s + 8, 4), 200));
            }
        }
    }
    close(fd);
    bool fine = !r.empty() && digit(r[0]) && std::all_of(r.begin(), r.end(), [](char c) { return c > 32 && c < 127 && c != '/'; });
    return fine ? r : std::string();
}

std::optional<Named> name_of(sv f) {
    static const std::pair<const char*, Named::What> kinds[] = {{"vmlinuz", Named::Image}, {"vmlinux", Named::Image}, {"bzImage", Named::Image}, {"kernel", Named::Image}, {"linux", Named::Image},
        {"initramfs", Named::Initramfs}, {"initrd", Named::Initramfs}, {"System.map", Named::Map}, {"System", Named::Map}, {"config", Named::Settings}};
    for (auto& [k, what] : kinds) {
        if (!f.starts_with(k)) continue;
        sv rest = f.substr(sv(k).size());
        if (!rest.empty() && rest[0] != '-' && rest[0] != '.') continue;
        Named n;
        n.what = what;
        for (bool again = true; again;) {
            again = false;
            for (sv end : {".old", "-old", ".img", ".efi"})
                if (rest.ends_with(end)) rest.remove_suffix(end.size()), again = true, n.old = n.old || end.ends_with("old"), n.dash = n.dash || end == "-old";
        }
        if (!rest.empty()) rest.remove_prefix(1);
        n.stem = rest;
        for (sv arch : {"x86_64-", "x86-", "amd64-", "aarch64-", "arm64-", "genkernel-"})
            if (rest.starts_with(arch) && rest.size() > arch.size()) rest.remove_prefix(arch.size());
        if (!rest.empty() && digit(rest[0]) && rest.find('.') != sv::npos) n.release = rest;
        return n;
    }
    return std::nullopt;
}

namespace {
bool is_kernel_package(sv cp) {
    if (!cp.starts_with("sys-kernel/")) return false;
    sv n = cp.substr(11);
    return n != "linux-headers" && n != "linux-docs" && n != "installkernel" && n != "linux-firmware";
}
struct Owner { // an installed package
    std::string cpv;
    std::vector<std::string> trees, releases;
    uint64_t size = 0;
    bool dist = false;
};
std::vector<Owner> owners(const Installed& inst) {
    std::vector<Owner> r;
    for (Pkg* p : inst.all) {
        if (p->dir.empty() || !is_kernel_package(p->cp)) continue;
        auto inherited = read_file(p->dir + "/INHERITED").value_or("");
        bool dist = false, sources = false;
        each_word(inherited, [&](sv w) { dist = dist || w == "kernel-install" || w == "kernel-build", sources = sources || w == "kernel-2"; });
        if (!dist && !sources) continue;
        Owner o;
        o.cpv = p->cpv(), o.dist = dist;
        o.size = std::strtoull(std::string(trim(read_file(p->dir + "/SIZE").value_or(""))).c_str(), nullptr, 10);
        std::set<std::string> trees, releases;
        each_line(read_file(p->dir + "/CONTENTS").value_or(""), [&](sv l) {
            if (!l.starts_with("dir ")) return;
            sv d = l.substr(4);
            auto one = [&](sv base, std::set<std::string>& to) {
                if (d.starts_with(base) && d.size() > base.size() && d.find('/', base.size()) == sv::npos) to.emplace(d);
            };
            one("/usr/src/", trees);
            one("/lib/modules/", releases), one("/usr/lib/modules/", releases);
        });
        o.trees.assign(trees.begin(), trees.end());
        for (auto& x : releases) o.releases.push_back(base_name(x));
        r.push_back(std::move(o));
    }
    return r;
}
} // namespace

std::map<std::string, bool> kernel_packages(const Config&, Tree& t) {
    std::map<std::string, bool> r;
    for (auto& n : t.names("sys-kernel")) {
        std::string cp = "sys-kernel/" + n;
        if (!is_kernel_package(cp)) continue;
        for (Pkg* p : t.versions(cp)) {
            bool dist = false, sources = false;
            // The cache names eclasses with their checksums between tabs.
            std::string e = std::string(p->meta("_eclasses_")) + "\t" + std::string(p->meta("INHERITED"));
            std::replace(e.begin(), e.end(), '\t', ' ');
            each_word(e, [&](sv w) { dist = dist || w == "kernel-install" || w == "kernel-build", sources = sources || w == "kernel-2"; });
            if (dist || sources) {
                r[cp] = dist;
                break;
            }
        }
    }
    return r;
}

std::vector<Kernel> inventory(const Config& c, const Installed& inst, bool sizes) {
    std::map<std::string, Kernel> by; // release
    std::vector<Kernel> rest;
    auto at = [&](const std::string& release) -> Kernel& {
        auto& k = by[release];
        k.release = release;
        return k;
    };
    auto sys = [&](const std::string& p) { return c.root + p; };
    for (auto& m : list_dir(sys("/lib/modules")))
        if (is_dir(sys("/lib/modules/" + m)) && digit(m[0])) {
            auto& k = at(m);
            k.modules = "/lib/modules/" + m;
            k.modules_ok = exists(sys(k.modules + "/modules.dep"));
        }
    // Trees, and which release each of them became.
    std::map<std::string, std::string> tree_release;
    for (auto& d : list_dir(sys("/usr/src"))) {
        std::string t = "/usr/src/" + d;
        struct stat st;
        if (!d.starts_with("linux-") || lstat(sys(t).c_str(), &st) || !S_ISDIR(st.st_mode)) continue;
        tree_release[t] = trim(read_file(sys(t + "/include/config/kernel.release")).value_or(""));
    }
    for (auto& [r, k] : by) // what the modules say about where they were built
        for (const char* l : {"/build", "/source"}) {
            std::string to = link_target(sys(k.modules + l));
            if (k.tree.empty() && tree_release.contains(to)) k.tree = to;
        }
    for (auto& [t, r] : tree_release)
        if (!r.empty())
            if (auto& k = at(r); k.tree.empty()) k.tree = t;
    // "-old" can also be what somebody calls a kernel.
    auto settle = [&](Named& n) {
        if (n.dash && by.contains(n.release + "-old")) n.release += "-old", n.stem += "-old", n.old = false;
    };
    // Files. An image knows its release, whatever its name is.
    struct Found {
        std::string path;
        Named name;
    };
    std::vector<Found> later;
    std::map<std::string, std::string> stem_release; // "current" -> what vmlinuz-current is
    std::set<std::string> seen;
    for (const char* dir : boot_dirs) {
        std::string real = real_path(sys(dir));
        if (real.empty() || !seen.insert(real).second) continue;
        bool unified = std::string(dir).ends_with("/EFI/Linux");
        for (auto& f : list_dir(sys(dir))) {
            std::string p = std::string(dir) + "/" + f;
            struct stat st;
            if (lstat(sys(p).c_str(), &st) || S_ISDIR(st.st_mode)) continue;
            auto n = name_of(f);
            if (unified && f.ends_with(".efi")) n = n.value_or(Named{Named::Image, "", f});
            if (!n) continue;
            settle(*n);
            if (n->what != Named::Image) {
                later.push_back({p, *n});
                continue;
            }
            std::string inside = image_release(sys(p));
            std::string r = inside.empty() ? n->release : inside;
            if (r.empty()) continue;
            auto& k = at(r);
            // "own": the name has the release in it, so nothing else will ever be there
            bool own = unified ? f.find(r) != std::string::npos : n->release == r;
            (own ? k.files : k.copies).push_back({p, size_of(sys(p))});
            if (own && !n->old) k.image = p, k.built = time_of(sys(p));
            if (!own) stem_release[std::string(dir) + "/" + n->stem + (n->old ? ".old" : "")] = r;
            if (unified) k.initramfs.push_back(p);
        }
    }
    // Entries of the kind systemd made: a directory per release.
    for (const char* dir : {"/boot", "/efi", "/boot/efi"})
        for (auto& token : list_dir(sys(dir)))
            for (auto& r : digit(token[0]) || token.size() == 32 || token == "gentoo" ? list_dir(sys(std::string(dir) + "/" + token)) : std::vector<std::string>()) {
                std::string p = std::string(dir) + "/" + token + "/" + r;
                if (!digit(r[0]) || !exists(sys(p + "/linux"))) continue;
                auto& k = at(r);
                if (std::any_of(k.files.begin(), k.files.end(), [&](auto& f) { return f.path == p + "/linux"; })) continue;
                for (auto& f : list_dir(sys(p))) {
                    k.files.push_back({p + "/" + f, size_of(sys(p + "/" + f))});
                    if (f.starts_with("init")) k.initramfs.push_back(p + "/" + f);
                }
                k.image = p + "/linux", k.built = time_of(sys(k.image));
            }
    for (auto& [p, n] : later) {
        std::string stem = dir_name(p) + "/" + n.stem + (n.old ? ".old" : ""), r = n.release;
        bool own = !r.empty();
        if (!own)
            if (auto it = stem_release.find(stem); it != stem_release.end()) r = it->second;
        if (r.empty()) continue;
        auto& k = at(r);
        (own ? k.files : k.copies).push_back({p, size_of(sys(p))});
        if (own && n.what == Named::Initramfs && !n.old) k.initramfs.push_back(p);
        if (own && n.what == Named::Settings && !n.old) k.config = p;
    }
    // What systemd-boot reads for each.
    for (const char* dir : {"/boot/loader/entries", "/efi/loader/entries", "/boot/efi/loader/entries"}) {
        std::string real = real_path(sys(dir));
        if (real.empty() || !seen.insert(real).second) continue;
        for (auto& f : list_dir(sys(dir))) {
            if (!f.ends_with(".conf")) continue;
            std::string p = std::string(dir) + "/" + f, of;
            each_line(read_file(sys(p)).value_or(""), [&](sv l) {
                auto w = words(l);
                if (w.size() == 2 && w[0] == "version") of = w[1];
                if (w.size() == 2 && w[0] == "linux" && of.empty())
                    if (auto n = name_of(base_name(std::string(w[1])))) of = n->release;
            });
            if (auto it = by.find(of); it != by.end()) it->second.files.push_back({p, size_of(sys(p))});
        }
    }
    // Packages.
    std::set<std::string> owned;
    for (auto& o : owners(inst)) {
        bool found = false;
        for (auto& t : o.trees) owned.insert(t);
        for (auto& [r, k] : by) {
            bool mine = std::find(o.releases.begin(), o.releases.end(), r) != o.releases.end() || (!k.tree.empty() && std::find(o.trees.begin(), o.trees.end(), k.tree) != o.trees.end());
            if (mine) k.package = o.cpv, k.dist = o.dist, found = true;
        }
        if (found) continue;
        Kernel k;
        k.package = o.cpv, k.dist = o.dist, k.tree = o.trees.empty() ? "" : o.trees[0], k.tree_size = k.tree.empty() || exists(sys(k.tree)) ? o.size : 0;
        rest.push_back(std::move(k));
    }
    for (auto& [t, r] : tree_release) // sources whose package is gone, with what was built in them
        if (!owned.contains(t) && std::none_of(by.begin(), by.end(), [&](auto& x) { return x.second.tree == t; })) {
            Kernel k;
            k.tree = t;
            rest.push_back(std::move(k));
        }
    struct utsname u;
    std::string now = uname(&u) || !c.root.empty() ? "" : u.release;
    std::vector<Kernel> v;
    for (auto& [r, k] : by) v.push_back(std::move(k));
    v.insert(v.end(), rest.begin(), rest.end());
    std::vector<std::future<void>> jobs;
    for (auto& k : v) {
        k.sources = !k.tree.empty() && exists(sys(k.tree + "/Makefile"));
        if (k.image.empty()) // started from a copy only
            for (auto& f : k.copies)
                if (auto n = name_of(base_name(f.path)); n && n->what == Named::Image && !n->old && k.image.empty()) k.image = f.path, k.built = time_of(sys(f.path));
        // In a container the kernel that runs is not one of these.
        k.running = !k.release.empty() && k.release == now && (!k.modules.empty() || !k.image.empty());
        if (auto t = config_of(c, k); !t.empty()) {
            auto kc = read_kconfig(t);
            auto it = kc.find("CONFIG_MODULES");
            k.monolithic = it == kc.end() || it->second != "y";
        }
        k.bootable = !k.image.empty() && (k.modules_ok || k.monolithic);
        if (!k.built && !k.modules.empty()) k.built = time_of(sys(k.modules));
        if (sizes)
            jobs.push_back(std::async(std::launch::async, [&k, &c] {
                if (!k.modules.empty()) k.modules_size = disk_usage(c.root + k.modules);
                if (!k.tree.empty() && !k.release.empty()) k.tree_size = disk_usage(c.root + k.tree);
                if (!k.tree.empty() && k.package.empty()) k.tree_size = disk_usage(c.root + k.tree);
            }));
    }
    for (auto& j : jobs) j.get();
    auto key = [](const Kernel& k) {
        if (!k.release.empty()) return k.release;
        std::string s = k.package.empty() ? k.tree : k.package;
        size_t i = s.find_last_of('/') + 1;
        while (i < s.size() && !(digit(s[i]) && i && s[i - 1] == '-')) ++i;
        return s.substr(std::min(i, s.size()));
    };
    std::stable_sort(v.begin(), v.end(), [&](auto& a, auto& b) { return compare_releases(key(a), key(b)) > 0; });
    return v;
}

const Kernel& pick(const std::vector<Kernel>& v, const std::string& what, bool sources) {
    std::vector<const Kernel*> hit;
    auto version = [](const Kernel& k) {
        size_t i = k.package.find('/');
        while (i != std::string::npos && i + 1 < k.package.size() && !(k.package[i] == '-' && digit(k.package[i + 1]))) ++i;
        return i == std::string::npos || i + 1 >= k.package.size() ? std::string() : k.package.substr(i + 1);
    };
    std::string w = what.starts_with("=") ? what.substr(1) : what;
    for (auto& k : v)
        if (k.release == w || k.package == w || k.tree == w || (!k.tree.empty() && base_name(k.tree) == w) || (!k.package.empty() && base_name(k.package) == w)) hit.push_back(&k);
    if (hit.empty())
        for (auto& k : v)
            if (version(k) == w) hit.push_back(&k);
    if (hit.empty())
        for (auto& k : v)
            if (k.release.find(w) != std::string::npos || k.package.find(w) != std::string::npos) hit.push_back(&k);
    if (w.empty() || hit.empty()) fail("there is no kernel \"" + what + "\"; \"alm kernel\" lists them");
    if (sources && !hit.empty() && !hit[0]->tree.empty() && std::all_of(hit.begin(), hit.end(), [&](auto* k) { return k->tree == hit[0]->tree; })) return *hit[0];
    if (hit.size() > 1) {
        std::string s = "\"" + what + "\" can be more than one:";
        for (auto* k : hit) s += "\n  " + k->name();
        fail(s);
    }
    return *hit[0];
}

bool agree(const std::string& q, bool ask) {
    if (!ask) return true;
    if (!isatty(0)) fail("there is no terminal to ask in; --yes goes on without");
    std::fflush(stdout);
    tcflush(0, TCIFLUSH);
    std::fprintf(stderr, "\n%s [y/N] ", q.c_str());
    std::string l;
    for (int c; (c = std::getchar()) != EOF && c != '\n';) l += char(std::tolower(c));
    return l == "y" || l == "yes";
}
void backup(const Config& c, const std::string& path) {
    auto t = read_file(c.root + path);
    if (!t) return;
    std::string d = c.root + "/var/lib/alembique/boot/" + std::to_string(std::time(nullptr)), n = path.substr(1);
    std::replace(n.begin(), n.end(), '/', '-');
    make_dirs(d, 0700);
    write_file(d + "/" + n, *t, 0600);
    // A dozen is plenty.
    std::vector<std::string> v;
    for (auto& x : list_dir(c.root + "/var/lib/alembique/boot"))
        if (std::all_of(x.begin(), x.end(), digit)) v.push_back(x);
    for (size_t i = 0; i + 12 < v.size(); ++i) remove_tree(c.root + "/var/lib/alembique/boot/" + v[i]);
}
std::string self() { return real_path("/proc/self/exe"); }
void only_here(const Config& c) {
    if (!c.root.empty()) fail("this works on the running system only, not with --root");
    if (geteuid()) fail("only root can do this");
}
std::string not_mounted(sv fstab, sv mountinfo, bool menu_here) {
    std::set<std::string> there;
    for (auto& m : read_mounts(mountinfo)) there.insert(m.at);
    std::string r;
    each_line(fstab, [&](sv l) {
        auto w = words(l);
        if (w.size() < 3 || w[0][0] == '#') return;
        std::string at(w[1]);
        while (at.size() > 1 && at.back() == '/') at.pop_back();
        if (r.empty() && (at == "/boot" || (!menu_here && (at == "/efi" || at == "/boot/efi"))) && !there.contains(at)) r = at;
    });
    return r;
}
std::string not_mounted(const Config& c) {
    if (!c.root.empty()) return {};
    bool here = exists("/boot/grub/grub.cfg") || exists("/boot/grub2/grub.cfg");
    return not_mounted(read_file("/etc/fstab").value_or(""), read_file("/proc/self/mountinfo").value_or(""), here);
}
void need_boot(const Config& c, bool force) {
    if (force) return;
    auto at = not_mounted(c);
    if (!at.empty()) fail(at + " is in /etc/fstab and not mounted: mount " + at);
}

namespace {
void show(const Config& c, const std::vector<Kernel>& v, const Boot& b) {
    if (v.empty()) return void(std::puts("There are no kernels here. \"alm kernel available\" shows which ones could be installed."));
    size_t w = 7;
    for (auto& k : v) w = std::max(w, k.name().size());
    std::printf("%-*s  %-10s %9s  %-10s  %s\n", int(w), "kernel", "state", "size", "built", "from");
    for (auto& k : v) {
        std::string from = k.package.empty() ? "no package" : k.package, more;
        for (auto& f : k.copies)
            if (auto n = name_of(base_name(f.path)); n && n->what == Named::Image) more += " " + base_name(f.path);
        for (auto& e : b.entries)
            if (e.first && !k.release.empty() && e.release == k.release) from += ", starts by default";
        if (!more.empty()) from += ", also" + more;
        std::printf("%-*s  %-10s %9s  %-10s  %s\n", int(w), k.name().c_str(), k.state().c_str(), human(k.size()).c_str(), stamp(k.built).c_str(), from.c_str());
    }
    int bad = 0;
    Installed inst(c);
    for (auto& r : check(c, v, b, inst)) bad += r.bad;
    if (bad) std::printf("\n%d thing%s to look at: alm kernel boot check\n", bad, bad == 1 ? "" : "s");
}

struct Going {
    const Kernel* k;
    std::vector<std::string> paths; // files and directories, without the root
    std::string package;            // to be unmerged
};
bool safe_to_delete(const std::string& p, const Kernel& k) {
    if (p.find("/../") != std::string::npos || p.find("//") != std::string::npos || p.ends_with("/")) return false;
    if (p == k.modules) return !k.release.empty() && p == "/lib/modules/" + k.release && k.release.find('/') == std::string::npos;
    if (p == k.tree) return p.starts_with("/usr/src/linux-") && p.find('/', 9) == std::string::npos;
    return std::any_of(k.files.begin(), k.files.end(), [&](auto& f) { return f.path == p; });
}

int remove(const Config& c, const std::vector<Kernel>& all, const std::vector<const Kernel*>& what, bool ask, bool force, bool keep_sources) {
    if (what.empty()) return std::puts("Nothing to remove."), 0;
    auto going = [&](const Kernel& k) { return std::any_of(what.begin(), what.end(), [&](auto* x) { return x == &k; }); };
    Boot b = boot(c, all);
    for (auto* k : what)
        if (k->running && !force) fail(k->release + " is the kernel that runs; start another one first (or --force)");
    bool image_goes = std::any_of(what.begin(), what.end(), [](auto* k) { return !k->image.empty(); });
    if (image_goes && !force && std::none_of(all.begin(), all.end(), [&](auto& k) { return k.bootable && !going(k); }))
        fail("no other kernel here could start; that would leave the system without one (or --force)");
    std::vector<Going> plan;
    uint64_t total = 0;
    std::vector<std::string> warn;
    std::set<std::string> done;
    for (auto* k : what) {
        Going g;
        g.k = k;
        std::printf("%s (%s)\n", k->name().c_str(), k->state().c_str());
        auto add = [&](const std::string& p, uint64_t size) {
            if (p.empty() || !done.insert(p).second) return;
            if (!safe_to_delete(p, *k)) fail("will not delete " + p);
            std::printf("  %9s  %s\n", human(size).c_str(), p.c_str());
            g.paths.push_back(p), total += size;
        };
        for (auto& f : k->files) add(f.path, f.size);
        add(k->modules, k->modules_size);
        // One tree can have become several kernels.
        bool shared = std::any_of(all.begin(), all.end(), [&](auto& o) { return &o != k && !going(o) && ((!k->tree.empty() && o.tree == k->tree) || (!k->package.empty() && o.package == k->package)); });
        if (!shared && (!keep_sources || k->dist)) {
            if (!k->package.empty() && done.insert(k->package).second) g.package = k->package, std::printf("  package    %s\n", k->package.c_str());
            if (!k->tree.empty()) add(k->tree, k->tree_size);
        }
        for (auto& f : k->copies) {
            auto n = name_of(base_name(f.path));
            if (n && n->what == Named::Image && !k->modules.empty()) warn.push_back(f.path + " is this kernel, too. It stays, but will have no modules: put another one there before you start it");
        }
        for (auto& e : b.entries)
            if (e.first && !k->release.empty() && e.release == k->release) warn.push_back(k->release + " is what starts by default; afterwards it is the first entry that is left");
        plan.push_back(std::move(g));
    }
    std::printf("Together %s\n", human(total).c_str());
    for (auto& w : warn) std::printf(" * %s\n", w.c_str());
    if (!agree("Remove " + std::string(what.size() == 1 ? "it?" : "them?"), ask)) return std::puts("Nothing was changed."), 130;
    if (c.root.empty() && !snapshot_before(c, "removing kernel " + what[0]->name() + (what.size() > 1 ? " and " + std::to_string(what.size() - 1) + " more" : ""))) return 1;
    int failed = 0;
    for (auto& g : plan) {
        if (!g.package.empty()) {
            std::vector<std::string> v{self()};
            if (!c.root.empty()) v.insert(v.end(), {"--root", c.root});
            v.insert(v.end(), {"--unmerge", "--quiet", "=" + g.package});
            setenv("ALM_SNAPSHOTS", "no", 1); // there is one already
            setenv("CLEAN_DELAY", "0", 1);
            if (run(v)) {
                std::fprintf(stderr, " * %s could not be removed; its files stay\n", g.package.c_str());
                ++failed;
                continue;
            }
        }
        for (auto& p : g.paths) {
            struct stat st;
            std::string f = c.root + p;
            if (lstat(f.c_str(), &st)) continue;
            if (S_ISDIR(st.st_mode)) remove_tree(f);
            else if (unlink(f.c_str())) std::fprintf(stderr, " * %s: %s\n", p.c_str(), std::strerror(errno)), ++failed;
            if (p.find("/linux") != std::string::npos || p.find("/init") != std::string::npos) rmdir(dir_name(f).c_str()); // the directory of one release, once it is empty
        }
        std::printf(">>> %s is gone\n", g.k->name().c_str());
    }
    std::string l = c.root + "/usr/src/linux", to = link_target(l);
    if (!to.empty() && !exists(c.root + (to[0] == '/' ? to : "/usr/src/" + to))) {
        const Kernel* other = nullptr;
        for (auto& k : all)
            if (!other && !going(k) && !k.tree.empty() && !k.release.empty() && exists(c.root + k.tree)) other = &k;
        unlink(l.c_str());
        if (other && !symlink(base_name(other->tree).c_str(), l.c_str())) std::printf(" * /usr/src/linux is %s now\n", base_name(other->tree).c_str());
        else std::puts(" * /usr/src/linux pointed there and is gone, too");
    }
    if (c.root.empty())
        if (auto s = update_menu(c); !s.empty()) std::printf(" * %s\n", s.c_str());
    return failed != 0;
}

int available(const Config& c, const Installed& inst) {
    Tree tree(c);
    std::unique_ptr<Context> ctx; // for recipes that no cache knows
    if (c.root.empty()) ctx = std::make_unique<Context>(c), tree.generate = [&](const std::string& e, int r) { return ctx->metadata(e, r); };
    std::printf("%-32s %-14s %-14s %s\n", "package", "for you", "newest", "");
    for (auto& [cp, dist] : kernel_packages(c, tree)) {
        std::string best, newest, about;
        for (Pkg* p : tree.versions(cp)) {
            if (p->ver.starts_with("9999") || p->ver.find("99999") != std::string::npos) continue;
            if (newest.empty()) newest = p->ver, about = p->meta("DESCRIPTION");
            if (best.empty() && c.is_visible(*p)) best = p->ver;
        }
        std::string have;
        for (Pkg* p : inst.versions(cp)) have += (have.empty() ? "here: " : ", ") + std::string(p->ver);
        std::printf("%-32s %-14s %-14s %s%s%s\n", cp.c_str(), best.empty() ? "-" : best.c_str(), newest == best ? "" : newest.c_str(), dist ? "finished" : "sources", have.empty() ? "" : ", ", have.c_str());
    }
    if (Installed const& i = inst; i.versions("sys-kernel/cachyos-sources").empty() && c.repo_index("local") < 0) std::printf("%-32s %-14s %-14s %s\n", "cachyos", "", "", "sources, from github.com/CachyOS; looked up when you install it");
    std::puts("\nfinished: the package is built and installed as a kernel. sources: alm kernel install builds one from them.\nalm kernel install NAME, or NAME-VERSION");
    return 0;
}
const char* const usage = R"(alm kernel [list]                    kernels, what belongs to them and what is left over from old ones
alm kernel available                 packages with kernels
alm kernel install NAME[-VERSION]    install one; sources are built with the settings and patches below
                                    cachyos: the sources of CachyOS, from their releases on GitHub
                                    [--testing] versions that are marked so, too; [--config ...] as with build
alm kernel update [NAME]             the newest version of the one in use, with the same configuration
alm kernel build [KERNEL]            build again: [--config FILE|running|default] [--menu] [--clean] [--no-install]
alm kernel rename KERNEL NAME        builds it again as 7.4.0-NAME and removes the old one
alm kernel remove KERNEL...          image, initramfs, modules, sources and package: [--keep-sources] [--force]
alm kernel clean [--keep N]          old ones and leftovers; the running one, the default and the N newest (2) stay
alm kernel options [NAME=VALUE...]   settings for every build: hz, preempt, lto, ...; CONFIG_X=y works, too; NAME= forgets
alm kernel preset [NAME]              settings that go together: desktop, server, small
alm kernel diff KERNEL KERNEL        what is configured differently
alm kernel patches                   your own patches
alm kernel patches known             those that alm can fetch, for which kernels; settings that need one bring it
alm kernel patches add FILE|URL|NAME [--for NAME[-VERSION]]
alm kernel patches on|off|remove|check NUMBER
alm kernel initramfs [KERNEL]        make it again
alm kernel boot                      the boot menu
alm kernel boot default|next ENTRY   what starts always, or once
alm kernel boot timeout SECONDS
alm kernel boot args [add|remove|set ARGUMENT...]
alm kernel boot hooks KERNEL         run your scripts in /etc/kernel/postinst.d for it, as if it was just installed
alm kernel boot check|update         look for what would not start; write the menu again
alm kernel scheduler [NAME [MODE]|off]  exchanges the scheduler while the system runs (sched-ext); --once: until the
                                     next start; modes: auto, gaming, lowlatency, powersave, server
--yes does not ask; --root DIR is for list, remove, clean, options, patches and boot check in another system.
)";
} // namespace
} // namespace rp::kernel

namespace rp {
void tell_about_kernels(const Config& c, const std::vector<Merge>& plan) {
    if (!c.root.empty() || getenv("ALM_KERNEL")) return; // the kernel manager itself goes on with them
    for (auto& m : plan) {
        if (!m.pkg || m.rebuild || !m.pkg->cp.starts_with("sys-kernel/") || (m.old && m.old->ver == m.pkg->ver)) continue;
        bool sources = false;
        std::string e = std::string(m.pkg->meta("_eclasses_")) + "\t" + std::string(m.pkg->meta("INHERITED"));
        std::replace(e.begin(), e.end(), '\t', ' ');
        each_word(e, [&](sv w) { sources = sources || w == "kernel-2"; });
        if (sources && m.pkg->cp != "sys-kernel/linux-headers") std::fprintf(stderr, " * %s are sources only. A kernel is made from them with: alm kernel build %s\n", m.pkg->cpv().c_str(), std::string(m.pkg->ver).c_str());
    }
}
int kernel_command(const std::vector<std::string>& given) {
    using namespace kernel;
    setvbuf(stdout, nullptr, _IOLBF, 0); // in order with what other programs say, in a file, too
    std::vector<std::string> args;
    std::string root;
    bool ask = true, force = false, keep_sources = false;
    int keep = 2;
    for (size_t i = 0; i < given.size(); ++i) {
        auto& x = given[i];
        auto value = [&](sv name) -> std::string {
            if (x.size() > name.size()) return x.substr(name.size() + 1);
            if (i + 1 >= given.size()) fail(std::string(name) + " needs a value");
            return given[++i];
        };
        if (x == "-h" || x == "--help" || x == "help") return std::fputs(usage, stdout), 0;
        if (x == "--yes" || x == "-y") ask = false;
        else if (x == "--force") force = true;
        else if (x == "--keep-sources") keep_sources = true;
        else if (x == "--root" || x.starts_with("--root=")) root = value("--root");
        else if (x == "--keep" || x.starts_with("--keep=")) {
            std::string n = value("--keep");
            if (n.empty() || n.size() > 3 || !std::all_of(n.begin(), n.end(), [](char d) { return d >= '0' && d <= '9'; })) fail("--keep wants a number");
            keep = std::atoi(n.c_str());
        } else args.push_back(x);
    }
    while (root.ends_with("/")) root.pop_back();
    std::string what = args.empty() ? "list" : args[0];
    // Kernels and the menu can be looked after before there is a repository; only packages need the profile in it.
    static const std::set<std::string> packages{"build", "rename", "install", "update", "available", "patches", "patch"};
    Config::may_lack_repository = !packages.contains(what);
    Config c(root);
    Config::may_lack_repository = false;
    if (!args.empty()) args.erase(args.begin());
    if (what == "options" || what == "option") return option_command(c, args);
    if (what == "preset" || what == "presets") return preset_command(c, args);
    if (what == "patches" || what == "patch") return patch_command(c, args, ask);
    if (what == "build") return build_command(c, args, ask);
    if (what == "rename") return rename_command(c, args, ask);
    if (what == "install") return install_command(c, args, ask, false);
    if (what == "update") return install_command(c, args, ask, true);
    if (what == "initramfs") return initramfs_command(c, args);
    if (what == "boot") return boot_command(c, args, ask);
    if (what == "scheduler") return scheduler_command(args);
    Installed inst(c);
    if (what == "available") return available(c, inst);
    if (what == "list" && args.empty()) {
        auto v = inventory(c, inst);
        return show(c, v, boot(c, v)), 0;
    }
    if (what == "diff" && args.size() == 2) {
        auto v = inventory(c, inst, false);
        auto side = [&](const std::string& n) {
            if (n.find('/') != std::string::npos && !is_dir(n))
                if (auto t = read_file(n)) return read_kconfig(*t);
            auto t = config_of(c, pick(v, n));
            if (t.empty()) fail("the configuration of " + n + " is not known");
            return read_kconfig(t);
        };
        auto a = side(args[0]), b = side(args[1]);
        std::map<std::string, std::pair<std::string, std::string>> d;
        for (auto& [k, x] : a)
            if (auto it = b.find(k); x != (it == b.end() ? "n" : it->second)) d[k] = {x, it == b.end() ? "n" : it->second};
        for (auto& [k, x] : b)
            if (!a.contains(k) && x != "n") d[k] = {"n", x};
        for (auto& [k, x] : d) std::printf("%-44s %s -> %s\n", k.c_str(), x.first.c_str(), x.second.c_str());
        std::printf("%zu differences\n", d.size());
        return 0;
    }
    if (what == "remove" || what == "clean") {
        if (geteuid()) fail("only root can do this");
        need_boot(c, force);
        auto v = inventory(c, inst);
        std::vector<const Kernel*> go;
        if (what == "remove") {
            if (args.empty()) return std::fputs(usage, stderr), 2;
            for (auto& a : args)
                if (auto* k = &pick(v, a); std::find(go.begin(), go.end(), k) == go.end()) go.push_back(k);
        } else {
            Boot b = boot(c, v);
            for (auto& k : v) {
                bool first = std::any_of(b.entries.begin(), b.entries.end(), [&](auto& e) { return (e.first || e.next) && e.release == k.release; });
                if (k.running || first || !k.copies.empty() || k.state() == "not built" || (k.release.empty() && !k.package.empty())) continue;
                if (k.bootable && keep-- > 0) continue;
                go.push_back(&k);
            }
        }
        if (std::any_of(go.begin(), go.end(), [](auto* k) { return !k->package.empty(); })) Config complete(root); // or says what is missing, before anything is gone
        return kernel::remove(c, v, go, ask, force, keep_sources);
    }
    return std::fputs(usage, stderr), 2;
}
} // namespace rp
