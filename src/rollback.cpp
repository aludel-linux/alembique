// Snapshots of the system before it changes, and the way back.
//
// btrfs: everything is in .alm-snapshots/N, in the subvolume mounted at /.snapshots or at the top of the file system: "root" and the like are read-only snapshots of the
// subvolumes, "boot-root" is a writable copy that the boot menu can start, "info" says what it is. Going back moves the
// present subvolume into a snapshot of its own and puts a copy of the old one in its place, so nothing is lost.
// ZFS: ordinary snapshots called @alm-N.
// Before an update, the settings in home directories are kept as well (btrfs: a copy that shares its data; ZFS: a snapshot of
// the whole dataset), and data below /var/lib when it has a subvolume of its own. Only the newest update has them. Going
// back leaves them alone: single things are fetched with "restore".
#include "extras.hpp"

#include <algorithm>
#include <ctime>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/openat2.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <utility>

namespace rp {
std::vector<Mount> read_mounts(sv text) {
    std::vector<Mount> r;
    auto plain = [](sv s) { // \040 and friends
        std::string o;
        for (size_t i = 0; i < s.size(); ++i)
            if (s[i] == '\\' && i + 3 < s.size() + 0 && std::isdigit(static_cast<unsigned char>(s[i + 1]))) o += char((s[i + 1] - '0') * 64 + (s[i + 2] - '0') * 8 + (s[i + 3] - '0')), i += 3;
            else o += s[i];
        return o;
    };
    each_line(text, [&](sv l) {
        auto w = words(l);
        size_t d = 6;
        while (d < w.size() && w[d] != "-") ++d;
        if (d + 2 >= w.size()) return;
        r.push_back({std::string(w[2]), plain(w[3]), plain(w[4]), std::string(w[d + 1]), plain(w[d + 2]), std::string(w[5]) + (d + 3 < w.size() ? "," + std::string(w[d + 3]) : "")});
    });
    return r;
}
static const Mount* mount_of(const std::vector<Mount>& all, const std::string& path) {
    const Mount* best = nullptr;
    for (auto& m : all) { // of several at one place the last one is on top
        bool in = m.at == "/" || path == m.at || path.starts_with(m.at + "/");
        if (in && (!best || m.at.size() >= best->at.size())) best = &m;
    }
    return best;
}
std::vector<Mount> system_parts(const std::vector<Mount>& all, std::string& why) {
    std::vector<Mount> r;
    auto* root = mount_of(all, "/");
    if (!root || (root->type != "btrfs" && root->type != "zfs")) return r;
    r.push_back(*root);
    for (const char* p : {"/usr", "/etc", "/opt", "/var/db/pkg", "/var/lib/portage", "/var/lib/alembique"}) {
        auto* m = mount_of(all, p);
        if (std::any_of(r.begin(), r.end(), [&](auto& x) { return x.at == m->at; })) continue;
        bool same = m->type == root->type && (m->type == "zfs" ? m->source.substr(0, m->source.find('/')) == root->source.substr(0, root->source.find('/')) : m->dev == root->dev);
        if (!same) {
            why = m->at + " is on another file system (" + m->type + ") than /, so the two cannot go back together";
            return {};
        }
        r.push_back(*m);
    }
    return r;
}
static bool below(const std::string& p, const std::string& dir) { return dir == "/" || p == dir || p.starts_with(dir + "/"); }
static bool not_data(const std::string& p) { // containers and virtual machines: large, and with snapshots of their own
    for (const char* d : {"/var/lib/containers", "/var/lib/docker", "/var/lib/machines", "/var/lib/portables", "/var/lib/libvirt", "/var/lib/lxc", "/var/lib/lxd", "/var/lib/incus", "/var/lib/flatpak"})
        if (below(p, d)) return true;
    return p.find("/.local/share/containers/") != std::string::npos || p.find("/.snapshots") != std::string::npos;
}
std::vector<Mount> data_parts(const std::vector<Mount>& all, const std::vector<Mount>& system, sv wanted) {
    std::vector<Mount> r;
    if (system.empty() || wanted == "no" || wanted == "n") return r;
    auto& root = system[0];
    for (auto& m : all) {
        bool same = m.type == root.type && (m.type == "zfs" ? m.source.substr(0, m.source.find('/')) == root.source.substr(0, root.source.find('/')) : m.dev == root.dev);
        if (!same || not_data(m.at) || mount_of(all, m.at) != &m) continue;
        auto twice = [&](auto& x) { return x.at == m.at || (m.type == "zfs" ? x.source == m.source : x.root == m.root); };
        if (std::any_of(system.begin(), system.end(), twice) || std::any_of(r.begin(), r.end(), twice)) continue;
        bool want = m.at == "/var";
        each_word(wanted, [&](sv w) { want = want || below(m.at, std::string(w)); });
        if (want) r.push_back(m);
    }
    return r;
}
static const char* const store = ".alm-snapshots";
std::string snapshot_store(const std::vector<Mount>& all, const Mount& root) {
    size_t p = root.root.find(std::string("/") + store + "/"); // started from the boot menu: where this one is, the others are, too
    if (p != std::string::npos) return root.root.substr(1, p) + store;
    auto* m = mount_of(all, "/.snapshots");
    bool own = m && m->at == "/.snapshots" && m->type == "btrfs" && m->dev == root.dev && m->root.size() > 1;
    return own ? m->root.substr(1) + "/" + store : store;
}
std::string edit_fstab(sv text, const std::map<std::string, std::string>& subvolumes) {
    std::string r;
    each_line(text, [&](sv l) {
        std::string x(l);
        auto w = words(l);
        if (w.size() >= 4 && w[0][0] != '#' && w[2] == "btrfs") {
            std::string opts, id;
            bool changed = false;
            std::string all(w[3]);
            std::replace(all.begin(), all.end(), ',', ' ');
            std::vector<std::string> v;
            each_word(all, [&](sv o) { v.emplace_back(o); });
            for (auto& o : v)
                if (o.starts_with("subvol=")) {
                    std::string s = o.substr(7);
                    while (s.starts_with("/")) s.erase(0, 1);
                    if (auto it = subvolumes.find(s); it != subvolumes.end()) o = "subvol=/" + it->second, changed = true;
                }
            if (changed) {
                std::erase_if(v, [](auto& o) { return o.starts_with("subvolid="); });
                x = std::string(w[0]) + " " + std::string(w[1]) + " btrfs " + join(v, ",") + " " + std::string(w.size() > 4 ? w[4] : "0") + " " + std::string(w.size() > 5 ? w[5] : "0");
            }
        }
        r += x + "\n";
    });
    while (r.ends_with("\n\n")) r.pop_back();
    return r;
}

// ---- boot menus -----------------------------------------------------------------------
namespace {
std::string stamp(int64_t t) {
    char b[32];
    std::time_t x = t;
    std::tm tm;
    localtime_r(&x, &tm);
    std::strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
    return b;
}
std::string place_of(const Snapshot& s) { return (s.place.empty() ? std::string(store) : s.place) + "/" + s.id + "/boot-root"; }
// "linux /boot/vmlinuz root=... rootflags=a,subvol=X" with X exchanged; added where there was none.
std::string kernel_line(std::string l, const std::string& subvol, const std::string& to, bool arguments) {
    std::string out;
    size_t i = 0;
    bool done = false;
    while (i < l.size()) {
        size_t e = l.find_first_of(" \t", i);
        if (e == std::string::npos) e = l.size();
        std::string w = l.substr(i, e - i);
        if (w.starts_with("rootflags=")) {
            std::string v = w.substr(10), n;
            std::replace(v.begin(), v.end(), ',', ' ');
            each_word(v, [&](sv o) {
                if (!o.starts_with("subvol=") && !o.starts_with("subvolid=")) n += std::string(o) + ",";
            });
            w = "rootflags=" + n + "subvol=" + to, done = true;
        } else if (!subvol.empty() && w.starts_with("/" + subvol + "/")) {
            w = "/" + to + w.substr(subvol.size() + 1);
        }
        out += w;
        while (e < l.size() && (l[e] == ' ' || l[e] == '\t')) out += l[e++];
        i = e;
    }
    if (arguments && !done) out += " rootflags=subvol=" + to;
    return out;
}
bool fits(const std::string& kernel, const Snapshot& s) {
    return std::any_of(s.kernels.begin(), s.kernels.end(), [&](auto& k) { return kernel.ends_with("-" + k) || kernel.find(k) != std::string::npos; });
}
std::string title(const Snapshot& s) {
    std::string t = "Snapshot " + s.id + ", " + stamp(s.time) + ", " + s.why;
    std::string r;
    for (char c : t) r += std::isalnum(static_cast<unsigned char>(c)) || sv(" ,.:/@_-+=()").find(c) != sv::npos ? c : ' ';
    return r.substr(0, 100);
}
} // namespace

std::string grub_entries(sv cfg, const std::string& subvol, const std::vector<Snapshot>& v) {
    struct Entry {
        std::vector<std::string> body;
        std::string kernel;
    };
    std::vector<Entry> all;
    std::optional<Entry> open;
    int depth = 0;
    each_line(cfg, [&](sv l) {
        sv t = trim(l);
        if (!open) {
            if (t.starts_with("menuentry ") && t.ends_with("{")) open.emplace(), depth = 1;
            return;
        }
        if (t.ends_with("{")) ++depth;
        if (t == "}" && !--depth) {
            if (!open->kernel.empty()) all.push_back(*open);
            open.reset();
            return;
        }
        auto w = words(t);
        if (w.size() > 1 && (w[0] == "linux" || w[0] == "linuxefi" || w[0] == "linux16") && std::any_of(w.begin(), w.end(), [](sv x) { return x.starts_with("root="); })) open->kernel = w[1];
        open->body.emplace_back(l);
    });
    if (all.empty() || v.empty()) return {};
    std::string r = "submenu 'Snapshots of the system' {\n";
    for (size_t i = v.size(); i-- > 0;) {
        auto& s = v[i];
        const Entry* use = &all[0];
        for (auto& e : all)
            if (fits(e.kernel, s)) {
                use = &e;
                break;
            }
        r += "  menuentry '" + title(s) + "' {\n";
        for (auto& l : use->body) {
            auto w = words(l);
            bool linux_ = w.size() > 1 && w[0].starts_with("linux");
            r += "  " + (linux_ || (!w.empty() && w[0].starts_with("initrd")) ? kernel_line(l, subvol, place_of(s), linux_) : l) + "\n";
        }
        r += "  }\n";
    }
    return r + "}\n";
}
const char* const limine_begin = "# >>> alm snapshots: written by alm, changes here are lost";
const char* const limine_end = "# <<< alm snapshots";
std::string limine_menu(sv conf, const std::string& subvol, const std::vector<Snapshot>& v) {
    std::string r(conf);
    if (size_t b = r.find(limine_begin); b != std::string::npos) {
        size_t e = r.find(limine_end, b), n = e == std::string::npos ? e : r.find('\n', e);
        r.erase(b, n == std::string::npos ? n : n + 1 - b);
        while (r.ends_with("\n\n")) r.pop_back();
    }
    struct Entry {
        std::vector<std::string> body;
        std::string kernel;
        bool linux_ = false, root = false;
    };
    std::vector<Entry> all;
    bool in = false;
    each_line(r, [&](sv l) {
        l = trim(l);
        if (l.empty() || l[0] == '#') return;
        if (l[0] == '/') return all.emplace_back(), void(in = true);
        size_t c = l.find(':');
        if (!in || c == sv::npos) return;
        std::string k(l.substr(0, c)), val(trim(l.substr(c + 1)));
        std::transform(k.begin(), k.end(), k.begin(), [](unsigned char x) { return char(std::tolower(x)); });
        auto& e = all.back();
        if (k == "comment") return;
        if (k == "protocol") e.linux_ = val == "linux";
        if (k == "path" || k == "kernel_path") e.kernel = val;
        if (k.ends_with("path") && val.find('#') != std::string::npos) fail("limine.conf names files with their checksums, as for Secure Boot. A changed limine.conf might not start any more, so it is as it was");
        if (k == "cmdline" || k == "kernel_cmdline") {
            e.root = (" " + val).find(" root=") != std::string::npos;
            val = kernel_line(val, subvol, "@@", true);
        } else if (size_t p = val.find("):/"); p != std::string::npos && k.ends_with("path") && !subvol.empty() && sv(val).substr(p + 3).starts_with(subvol + "/")) {
            val = val.substr(0, p + 3) + "@@" + val.substr(p + 3 + subvol.size());
        }
        e.body.push_back(k + ": " + val);
    });
    std::erase_if(all, [](auto& e) { return !e.linux_ || !e.root || e.kernel.empty(); });
    if (all.empty() || v.empty()) return r;
    if (!r.empty() && r.back() != '\n') r += '\n';
    r += std::string("\n") + limine_begin + "\n/Snapshots of the system\n";
    for (size_t i = v.size(); i-- > 0;) {
        const Entry* use = &all[0];
        for (auto& e : all)
            if (fits(e.kernel, v[i])) {
                use = &e;
                break;
            }
        r += "//" + title(v[i]) + "\n";
        for (std::string l : use->body) {
            for (size_t p; (p = l.find("@@")) != std::string::npos;) l.replace(p, 2, place_of(v[i]));
            r += "    " + l + "\n";
        }
    }
    return r + limine_end + "\n";
}
std::optional<std::string> loader_entry(sv conf, const std::string& subvol, const Snapshot& s) {
    std::string r = "title " + title(s) + "\n", args;
    bool kernel = false;
    each_line(conf, [&](sv l) {
        auto w = words(l);
        if (w.size() < 2 || w[0][0] == '#' || w[0] == "title" || w[0] == "sort-key" || w[0] == "version") return;
        if (w[0] == "options") {
            args += " " + std::string(trim(trim(l).substr(7)));
            return;
        }
        kernel = kernel || w[0] == "linux" || w[0] == "efi";
        r += std::string(l) + "\n";
    });
    if (!kernel || args.find("root=") == std::string::npos) return {};
    return r + "sort-key zz-alm\noptions " + kernel_line(args.substr(1), subvol, place_of(s), true) + "\n";
}

// ---- btrfs and ZFS -----------------------------------------------------------------------
namespace {
std::string must(std::vector<std::string> argv) {
    Spawn s;
    s.argv = std::move(argv);
    int p[2];
    if (pipe2(p, O_CLOEXEC)) fail_errno("pipe");
    s.err = p[1];
    auto r = capture(s);
    close(p[1]);
    std::string e;
    char b[2048];
    for (ssize_t n; (n = read(p[0], b, sizeof b)) > 0;) e.append(b, size_t(n));
    close(p[0]);
    if (r.status) fail(join({s.argv.begin(), s.argv.begin() + long(std::min<size_t>(3, s.argv.size()))}) + ": " + std::string(trim(e.empty() ? r.out : e)));
    return r.out;
}
bool subvolume(const std::string& p) {
    struct stat st;
    return !lstat(p.c_str(), &st) && S_ISDIR(st.st_mode) && st.st_ino == 256;
}
int number(const std::string& s) { return s.empty() || s.find_first_not_of("0123456789") != std::string::npos ? 0 : std::atoi(s.c_str()); }

class Backend {
public:
    virtual ~Backend() = default;
    virtual std::vector<Snapshot> list() = 0; // oldest first
    virtual void create(Snapshot& s, bool data) = 0;
    virtual void forget_data(Snapshot& s) = 0;
    virtual void remove(const Snapshot& s) = 0;
    virtual std::string back_to(const Snapshot& s) = 0; // what to tell afterwards
    virtual std::set<std::string> packages(const Snapshot& s) = 0;
    // The directory in the snapshot that `path` was below, and the rest of the path.
    virtual std::pair<std::string, std::string> find(const Snapshot& s, const std::string& path) = 0;
    virtual bool loses_newer() const { return false; } // going back deletes the snapshots made since
    virtual std::string booted() { return {}; } // the snapshot that is running
    virtual std::string boot_menu(const std::string&) { return "ZFSBootMenu lists and starts the snapshots of ZFS by itself; for other loaders there is nothing here."; }
};

// Of the places that a snapshot has, the innermost one around `path`.
std::pair<std::string, std::string> longest(const std::map<std::string, std::string>& at, const std::string& path, const std::function<std::string(const std::string&)>& where) {
    const std::pair<const std::string, std::string>* best = nullptr;
    for (auto& x : at)
        if (below(path, x.first) && (!best || x.first.size() > best->first.size())) best = &x;
    if (!best) fail("the snapshot does not have " + path);
    return {where(best->second), path.substr(best->first == "/" ? 0 : best->first.size())};
}

class Btrfs : public Backend {
public:
    Btrfs(std::vector<Mount> parts, std::vector<Mount> data, std::string cmdline, std::string where) : parts_(std::move(parts)), data_(std::move(data)), cmdline_(std::move(cmdline)), store_(std::move(where)) {
        if (!in_path("btrfs")) fail("snapshots need the program btrfs (sys-fs/btrfs-progs)");
        std::string dev = parts_[0].source;
        if (!exists(dev)) { // "/dev/root"
            each_word(cmdline_, [&](sv w) {
                if (!w.starts_with("root=")) return;
                w.remove_prefix(5);
                dev = w.starts_with("UUID=") ? "/dev/disk/by-uuid/" + std::string(w.substr(5)) : w.starts_with("LABEL=") ? "/dev/disk/by-label/" + std::string(w.substr(6)) : std::string(w);
            });
        }
        char t[] = "/run/alm-top.XXXXXX", t2[] = "/tmp/alm-top.XXXXXX";
        const char* d = mkdtemp(t);
        if (!d) d = mkdtemp(t2);
        if (!d) fail_errno("cannot make a directory to mount to");
        top_ = d;
        if (mount(dev.c_str(), d, "btrfs", MS_NOATIME | MS_NOSUID | MS_NODEV, "subvolid=5")) {
            int e = errno;
            rmdir(d);
            errno = e;
            fail_errno("cannot mount the top of " + dev);
        }
        // A system from before there was a subvolume for them goes on at the top; what another system has there is not its own.
        auto any = [&](const std::string& at) {
            dir_ = top_ + "/" + at;
            auto v = list();
            return std::any_of(v.begin(), v.end(), [&](auto& x) { return x.parts.contains("root") && x.parts.at("root") == parts_[0].root.substr(1); });
        };
        if (store_ != store && !any(store_) && any(store)) store_ = store;
        dir_ = top_ + "/" + store_;
        for (auto& p : parts_) {
            std::string n = p.at == "/" ? "root" : p.at.substr(1), v = p.root.substr(1);
            std::replace(n.begin(), n.end(), '/', '-');
            // Started from the boot menu: this stands for the subvolume it is a copy of.
            if (v.starts_with(store_ + "/")) {
                std::string id = v.substr(store_.size() + 1);
                running_ = id.substr(0, id.find('/'));
                Snapshot s = read(running_);
                if (auto it = s.parts.find(n); it != s.parts.end()) v = it->second;
            }
            now_[n] = v;
        }
    }
    ~Btrfs() override {
        if (umount2(top_.c_str(), 0)) umount2(top_.c_str(), MNT_DETACH);
        rmdir(top_.c_str());
    }
    std::string booted() override { return running_; }
    std::vector<Snapshot> list() override {
        std::vector<Snapshot> r;
        for (auto& n : list_all(dir_))
            if (number(n) && exists(dir_ + "/" + n + "/info")) r.push_back(read(n));
        std::sort(r.begin(), r.end(), [](auto& a, auto& b) { return number(a.id) < number(b.id); });
        return r;
    }
    void create(Snapshot& s, bool data) override {
        for (auto& p : parts_)
            if (!subvolume(p.at)) fail(p.at + " is not a subvolume");
        begin(s);
        s.parts = now_;
        std::string d = dir_ + "/" + s.id;
        try {
            for (auto& p : parts_) sync_dir(p.at);
            for (size_t i = 0; i < parts_.size(); ++i) must({"btrfs", "subvolume", "snapshot", "-r", parts_[i].at, d + "/" + name(parts_[i])});
            for (size_t i = 0; data && i < data_.size(); ++i) {
                std::string n = "data-" + std::to_string(i + 1);
                try {
                    sync_dir(data_[i].at);
                    const std::string& at = data_[i].at;
                    bool homes = at == "/home", home = at == "/root" || at.starts_with("/home/");
                    std::string to = d + "/" + n, from = homes || home ? d + "/tmp-" + std::to_string(i + 1) : to;
                    must({"btrfs", "subvolume", "snapshot", "-r", at, from}); // so that all files are of the same moment
                    if (homes) {
                        if (mkdir(to.c_str(), 0700)) fail_errno(to);
                        for (auto& u : list_all(from))
                            if (is_dir(from + "/" + u) && !subvolume_link(from + "/" + u)) left_out(at + "/" + u, keep_settings(from + "/" + u, to + "/" + u));
                    } else if (home) left_out(at, keep_settings(from, to));
                    if (from != to) must({"btrfs", "subvolume", "delete", from});
                    s.data[at] = n;
                } catch (const std::exception& e) { // the system can go back without it
                    std::fprintf(stderr, " * %s is not in the snapshot: %s\n", data_[i].at.c_str(), e.what());
                }
            }
            write(s);
        } catch (...) {
            drop(d);
            throw;
        }
        refresh();
    }
    void forget_data(Snapshot& s) override {
        for (auto& [at, n] : s.data) {
            std::string p = dir_ + "/" + s.id + "/" + n;
            if (subvolume(p)) must({"btrfs", "subvolume", "delete", p});
            else remove_tree(p);
        }
        s.data.clear();
        write(s);
    }
    void remove(const Snapshot& s) override {
        auto text = read_file("/proc/self/mountinfo");
        for (auto& m : read_mounts(text.value_or("")))
            if (m.dev == parts_[0].dev && m.root.starts_with("/" + store_ + "/" + s.id + "/")) fail("snapshot " + s.id + " is in use at " + m.at);
        drop(dir_ + "/" + s.id);
        refresh();
    }
    std::string back_to(const Snapshot& s) override {
        std::string d = dir_ + "/" + s.id;
        for (auto& [n, v] : s.parts)
            if (!subvolume(d + "/" + n)) fail("snapshot " + s.id + " is not complete: " + n + " is missing");
        if (std::set<std::string> a, b; true) {
            for (auto& [n, v] : s.parts) a.insert(v);
            for (auto& [n, v] : now_) b.insert(v);
            if (a != b) fail("the subvolumes of the system are not the same any more: " + join({a.begin(), a.end()}, ", ") + " then, " + join({b.begin(), b.end()}, ", ") + " now");
        }
        // The system has to find the new subvolume by its name, or as the default.
        std::string fstab = read_file(d + "/root/etc/fstab").value_or("");
        bool by_number = cmdline_.find("subvolid=") != std::string::npos, whole = now_.at("root").empty();
        each_line(fstab, [&](sv l) {
            auto w = words(l);
            if (w.size() < 4 || w[0][0] == '#') return;
            for (auto& p : parts_)
                if (w[1] == p.at) by_number = by_number || w[3].find("subvolid=") != sv::npos, whole = whole && w[3].find("subvol=") == sv::npos;
        });
        if (by_number) fail("the system is mounted by the number of its subvolume (subvolid=, in /etc/fstab or on the kernel command line); after going back that would be the wrong one. Use subvol= first.");
        if (now_.at("root").empty() && (!whole || parts_.size() > 1 || cmdline_.find("subvol=") != std::string::npos))
            fail("the system is not in a subvolume of its own, and is mounted by name; it cannot be exchanged");
        std::string def = must({"btrfs", "subvolume", "get-default", top_});
        auto dw = words(def);
        std::string def_id(dw.size() > 1 ? dw[1] : "5");
        Snapshot was;
        was.why = "before going back to " + s.id, was.parts = now_, was.time = std::time(nullptr);
        begin(was);
        std::string keep = dir_ + "/" + was.id;
        std::vector<std::pair<std::string, std::string>> order; // subvolume, name; outer ones first
        for (auto& [n, v] : now_) order.emplace_back(v, n);
        std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.first.size() < b.first.size(); });
        std::vector<std::string> inner; // subvolumes in the system that no snapshot has: containers, virtual machines
        each_line(must({"btrfs", "subvolume", "list", top_}), [&](sv l) {
            size_t p = l.find(" path ");
            if (p == sv::npos) return;
            std::string x(l.substr(p + 6));
            if (x.starts_with(store_ + "/") || std::any_of(order.begin(), order.end(), [&](auto& o) { return o.first == x; })) return;
            bool under = std::any_of(order.begin(), order.end(), [&](auto& o) { return !o.first.empty() && x.starts_with(o.first + "/"); });
            if (under && std::none_of(inner.begin(), inner.end(), [&](auto& y) { return x.starts_with(y + "/"); })) inner.push_back(x);
        });
        std::string root_name = now_.at("root"), old_id;
        if (root_name.empty()) {
            root_name = "alm-system-" + was.id;
            must({"btrfs", "subvolume", "snapshot", d + "/root", top_ + "/" + root_name});
            was.parts.clear(); // the old one stays where it is, it cannot be moved
            drop(keep);
            must({"btrfs", "subvolume", "set-default", top_ + "/" + root_name});
        } else {
            old_id = trim(must({"btrfs", "inspect-internal", "rootid", top_ + "/" + root_name}));
            write(was);
            std::vector<std::pair<std::string, std::string>> moved; // from, to; to undo it
            try {
                for (auto& [v, n] : order) {
                    std::string from = top_ + "/" + v, to = keep + "/" + n;
                    for (auto& [ov, on] : order) // it went along with the one around it
                        if (ov != v && v.starts_with(ov + "/")) from = keep + "/" + on + v.substr(ov.size());
                    if (rename(from.c_str(), to.c_str())) fail_errno("cannot move the subvolume " + v);
                    moved.emplace_back(from, to);
                }
                for (auto& [v, n] : order) {
                    std::string to = top_ + "/" + v;
                    rmdir(to.c_str()); // what a snapshot shows in the place of an inner subvolume
                    must({"btrfs", "subvolume", "snapshot", d + "/" + n, to});
                }
            } catch (...) {
                for (size_t i = order.size(); i-- > 0;)
                    if (std::string p = top_ + "/" + order[i].first; subvolume(p) && std::any_of(moved.begin(), moved.end(), [&](auto& m) { return m.second == keep + "/" + order[i].second; }))
                        run_quiet({"btrfs", "subvolume", "delete", p});
                for (size_t i = moved.size(); i-- > 0;) {
                    rmdir(moved[i].first.c_str());
                    if (rename(moved[i].second.c_str(), moved[i].first.c_str())) std::fprintf(stderr, "!!! %s could not be put back; it is %s/%s\n", moved[i].first.c_str(), store_.c_str(), was.id.c_str());
                }
                throw;
            }
            for (auto& x : inner) {
                const std::pair<std::string, std::string>* in = nullptr;
                for (auto& o : order)
                    if (x.starts_with(o.first + "/")) in = &o;
                std::string from = keep + "/" + in->second + x.substr(in->first.size()), to = top_ + "/" + x;
                rmdir(to.c_str());
                if (rename(from.c_str(), to.c_str())) std::fprintf(stderr, " * The subvolume %s stayed with the old system, in %s/%s\n", x.c_str(), store_.c_str(), was.id.c_str());
            }
            if (def_id == old_id) must({"btrfs", "subvolume", "set-default", top_ + "/" + root_name});
        }
        refresh();
        std::string r = "The system is as it was in snapshot " + s.id + " from the next start on; until then the present one goes on running, and what you change now stays behind.";
        if (!was.parts.empty()) r += "\nThe present one is snapshot " + was.id + ".";
        return r;
    }
    std::set<std::string> packages(const Snapshot& s) override {
        std::set<std::string> r;
        std::string best, rest;
        for (auto& [n, v] : s.parts) {
            std::string at = n == "root" ? "" : "var-db-pkg" == n ? "/var/db/pkg" : n == "var-db" ? "/var/db" : n == "var" ? "/var" : "-";
            if (at != "-" && (best.empty() || at.size() > rest.size())) best = n, rest = at;
        }
        std::string d = dir_ + "/" + s.id + "/" + best + std::string("/var/db/pkg").substr(rest.size());
        for (auto& c : list_dir(d))
            for (auto& p : list_dir(d + "/" + c))
                if (p[0] != '-' && p[0] != '.') r.insert(c + "/" + p);
        return r;
    }
    std::pair<std::string, std::string> find(const Snapshot& s, const std::string& path) override {
        std::map<std::string, std::string> at = s.data;
        for (auto& p : parts_)
            if (s.parts.contains(name(p))) at[p.at] = name(p);
        for (auto& p : data_)
            if (below(path, p.at) && !s.data.contains(p.at)) fail("snapshot " + s.id + " does not have " + p.at + "; settings are only kept from before the last update, and with snapshots made by hand");
        return longest(at, path, [&](auto& n) { return dir_ + "/" + s.id + "/" + n; });
    }
    std::string boot_menu(const std::string& which) override {
        std::string state = dir_ + "/boot-menu";
        if (which == "off") {
            auto old = read_file(state);
            unlink(state.c_str());
            if (old) clear_menu(*old);
            unlink("/etc/grub.d/41_rp-snapshots");
            for (auto& s : list())
                for (auto& [n, v] : s.parts) run_quiet({"btrfs", "subvolume", "delete", dir_ + "/" + s.id + "/boot-" + n});
            return "The snapshots are not in the boot menu any more.";
        }
        make_dirs(dir_, 0700);
        std::string text, tell;
        std::vector<std::string> found; // "grub FILE", "loader DIRECTORY", "limine FILE"
        auto note = [&](const std::string& kind, const std::string& at) {
            if (std::none_of(found.begin(), found.end(), [&](auto& f) { return f.starts_with(kind); })) found.push_back(kind + " " + at);
        };
        for (const char* c : {"/boot/grub/grub.cfg", "/boot/grub2/grub.cfg", "/efi/grub/grub.cfg"})
            if (exists(c)) note("grub", c);
        for (std::string c : {"/boot", "/efi", "/boot/efi"})
            if (is_dir(c + "/loader/entries")) note("loader", c + "/loader/entries");
        // In the order in which Limine looks for it.
        for (std::string c : {"/EFI/limine/limine.conf", "/EFI/BOOT/limine.conf", "/boot/limine/limine.conf", "/boot/limine.conf", "/limine/limine.conf", "/limine.conf"})
            for (std::string m : {"/efi", "/boot/efi", "/boot", ""})
                if (exists(m + c)) note("limine", m + c);
        for (auto& f : found)
            if (text.empty() && (which == "on" || f.starts_with(which + " "))) text = f;
        if (which == "on" && found.size() > 1) {
            tell = "\nThis is for " + text.substr(0, text.find(' ')) + ". If another one starts this computer:";
            for (auto& f : found)
                if (f != text) tell += " alm snapshots boot-menu " + f.substr(0, f.find(' '));
        }
        if (text.empty()) fail("found neither GRUB (/boot/grub/grub.cfg), entries of systemd-boot (/boot/loader/entries) nor Limine (limine.conf); is /boot mounted?");
        if (auto old = read_file(state); old && *old != text + "\n") clear_menu(*old);
        if (text.starts_with("grub ")) {
            make_dirs("/etc/grub.d");
            write_file("/etc/grub.d/41_rp-snapshots", "#!/bin/sh\n# Written by \"alm snapshots boot-menu on\"; the entries themselves are in alm-snapshots.cfg, beside grub.cfg.\ncat <<'EOF'\n"
                                                      "if [ -f ${config_directory}/alm-snapshots.cfg ]; then\n  source ${config_directory}/alm-snapshots.cfg\nfi\nEOF\n", 0755);
            if (read_file(text.substr(5)).value_or("").find("alm-snapshots.cfg") == std::string::npos) tell += "\nOne step is left to you, once: grub-mkconfig -o " + text.substr(5);
        }
        write_file(state, text + "\n", 0600);
        std::string n = refresh();
        return n + tell;
    }

private:
    std::vector<Mount> parts_, data_;
    std::string cmdline_, store_, top_, dir_, running_;
    std::map<std::string, std::string> now_; // name -> subvolume

    static bool subvolume_link(const std::string& p) { return !link_target(p).empty(); }
    static void left_out(const std::string& home, const std::vector<std::string>& v) {
        if (!v.empty()) std::fprintf(stderr, " * Too many files to keep a copy, in %s: %s\n", home.c_str(), join(v, ", ").c_str());
    }
    static void run_quiet(std::vector<std::string> v) {
        try {
            must(std::move(v));
        } catch (const std::exception&) {}
    }
    static void sync_dir(const std::string& p) {
        if (int fd = open(p.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); fd >= 0) syncfs(fd), close(fd);
    }
    static std::string name(const Mount& p) {
        std::string n = p.at == "/" ? "root" : p.at.substr(1);
        std::replace(n.begin(), n.end(), '/', '-');
        return n;
    }
    void begin(Snapshot& s) {
        make_dirs(dir_);
        chmod(dir_.c_str(), 0700); // old programs with old holes are in there
        int last = 0;
        for (auto& n : list_all(dir_)) last = std::max(last, number(n));
        do s.id = std::to_string(++last);
        while (mkdir((dir_ + "/" + s.id).c_str(), 0700) && errno == EEXIST);
        for (auto& k : list_dir("/lib/modules")) s.kernels.push_back(k);
    }
    void write(const Snapshot& s) {
        std::string t = "time " + std::to_string(s.time) + "\nwhy " + s.why + "\n" + (s.automatic ? "automatic\n" : "");
        for (auto& [n, v] : s.parts) t += "part " + n + " " + v + "\n";
        for (auto& [at, n] : s.data) t += "data " + n + " " + at + "\n";
        for (auto& k : s.kernels) t += "kernel " + k + "\n";
        write_file(dir_ + "/" + s.id + "/info", t, 0600);
    }
    Snapshot read(const std::string& id) {
        Snapshot s;
        s.id = id, s.place = store_;
        if (auto t = read_file(dir_ + "/" + id + "/info")) each_line(*t, [&](sv l) {
            sv k = l.substr(0, l.find(' ')), v = k.size() < l.size() ? l.substr(k.size() + 1) : sv{};
            if (k == "time") s.time = std::strtoll(std::string(v).c_str(), nullptr, 10);
            else if (k == "why") s.why = v;
            else if (k == "automatic") s.automatic = true;
            else if (k == "kernel") s.kernels.emplace_back(v);
            else if (k == "data" && v.find(' ') != sv::npos) s.data[std::string(v.substr(v.find(' ') + 1))] = v.substr(0, v.find(' '));
            else if (k == "part") s.parts[std::string(v.substr(0, v.find(' ')))] = v.find(' ') == sv::npos ? "" : v.substr(v.find(' ') + 1);
        });
        return s;
    }
    void drop(const std::string& d) {
        for (auto& n : list_all(d))
            if (subvolume(d + "/" + n)) must({"btrfs", "subvolume", "delete", d + "/" + n});
        remove_tree(d);
    }
    void clear_menu(const std::string& state) {
        std::string kind = state.substr(0, state.find(' ')), at(trim(sv(state).substr(kind.size())));
        if (kind == "grub") unlink((dir_name(at) + "/alm-snapshots.cfg").c_str());
        else if (kind == "limine") {
            if (auto t = read_file(at))
                if (std::string n = limine_menu(*t, "", {}); n != *t) write_file(at, n, 0644);
        } else
            for (auto& n : list_dir(at))
                if (n.starts_with("alm-snapshot-") && n.ends_with(".conf")) unlink((at + "/" + n).c_str());
    }
    // Writes the entries again, when there is to be a menu.
    std::string refresh() {
        auto state = read_file(dir_ + "/boot-menu");
        if (!state) return {};
        std::string kind = state->substr(0, state->find(' ')), at(trim(sv(*state).substr(kind.size())));
        auto all = list();
        for (auto& s : all) {
            std::map<std::string, std::string> to;
            bool made = false;
            for (auto& [n, v] : s.parts) {
                std::string b = store_ + "/" + s.id + "/boot-" + n, from = dir_ + "/" + s.id + "/" + n;
                to[v] = b;
                if (!subvolume(top_ + "/" + b) && subvolume(from)) must({"btrfs", "subvolume", "snapshot", from, top_ + "/" + b}), made = true;
            }
            std::string f = dir_ + "/" + s.id + "/boot-root/etc/fstab";
            if (auto t = read_file(f); t && made) write_file(f, edit_fstab(*t, to));
        }
        std::string subvol = now_.at("root");
        if (kind == "grub") {
            std::string t = grub_entries(read_file(at).value_or(""), subvol, all);
            if (t.empty() && !all.empty()) return "There is no entry with a kernel and root= in " + at + " to make others from.";
            write_file(dir_name(at) + "/alm-snapshots.cfg", t, 0600);
            return "The boot menu has " + std::to_string(all.size()) + " snapshots.";
        }
        if (kind == "limine") {
            std::string t = read_file(at).value_or(""), n = limine_menu(t, subvol, all);
            if (!all.empty() && n.find(limine_begin) == std::string::npos) return "There is no entry with protocol: linux and root= in " + at + " to make others from.";
            if (n != t) write_file(at, n, 0644);
            return "The boot menu has " + std::to_string(all.size()) + " snapshots.";
        }
        clear_menu(*state);
        std::vector<std::string> confs;
        for (auto& n : list_dir(at))
            if (n.ends_with(".conf") && !n.starts_with("alm-snapshot-")) confs.push_back(read_file(at + "/" + n).value_or(""));
        size_t n = 0;
        for (auto& s : all) {
            std::optional<std::string> e;
            for (bool exact : {true, false})
                for (auto& c : confs)
                    if (!e && (!exact || fits(c, s))) e = loader_entry(c, subvol, s);
            if (e) write_file(at + "/alm-snapshot-" + std::string(6 - std::min<size_t>(6, s.id.size()), '0') + s.id + ".conf", *e, 0644), ++n;
        }
        return "The boot menu has " + std::to_string(n) + " snapshots.";
    }
};

class Zfs : public Backend {
public:
    Zfs(const std::vector<Mount>& parts, const std::vector<Mount>& data) : places_(parts) {
        if (!in_path("zfs")) fail("snapshots need the program zfs (sys-fs/zfs)");
        for (auto& p : parts) sets_.push_back(p.source);
        for (auto& p : data) data_[p.source] = p.at;
    }
    std::vector<Snapshot> list() override {
        std::map<int, Snapshot> r;
        std::vector<std::string> of = sets_;
        for (auto& [d, at] : data_) of.push_back(d);
        for (auto& d : of)
            each_line(must({"zfs", "list", "-H", "-p", "-t", "snapshot", "-d", "1", "-o", "name,creation,alm:auto,alm:why", d}), [&](sv l) {
                std::vector<std::string> f;
                for (size_t i = 0; i <= l.size();) {
                    size_t e = std::min(l.find('\t', i), l.size());
                    f.emplace_back(l.substr(i, e - i));
                    i = e + 1;
                }
                size_t at = f[0].find("@alm-");
                if (f.size() < 4 || at == std::string::npos || !number(f[0].substr(at + 4))) return;
                auto& s = r[number(f[0].substr(at + 4))];
                s.id = f[0].substr(at + 4), s.time = std::strtoll(f[1].c_str(), nullptr, 10), s.automatic = f[2] == "1", s.why = f[3];
                if (auto it = data_.find(d); it != data_.end()) s.data[it->second] = d;
                else s.parts[d] = "";
            });
        std::vector<Snapshot> v;
        for (auto& [n, s] : r) v.push_back(s);
        return v;
    }
    void create(Snapshot& s, bool data) override {
        auto v = list();
        s.id = std::to_string(v.empty() ? 1 : number(v.back().id) + 1);
        std::vector<std::string> c{"zfs", "snapshot", "-o", "alm:why=" + s.why, "-o", std::string("alm:auto=") + (s.automatic ? "1" : "0")};
        for (auto& d : sets_) c.push_back(d + "@alm-" + s.id), s.parts[d] = "";
        if (data)
            for (auto& [d, at] : data_) c.push_back(d + "@alm-" + s.id), s.data[at] = d;
        must(c); // all of them at one moment
    }
    void forget_data(Snapshot& s) override {
        for (auto& [at, d] : s.data) must({"zfs", "destroy", d + "@alm-" + s.id});
        s.data.clear();
    }
    void remove(const Snapshot& s) override {
        for (auto& [d, x] : s.parts) must({"zfs", "destroy", d + "@alm-" + s.id});
        for (auto& [at, d] : s.data) must({"zfs", "destroy", d + "@alm-" + s.id});
    }
    std::pair<std::string, std::string> find(const Snapshot& s, const std::string& path) override {
        std::map<std::string, std::string> at;
        for (auto& [p, d] : s.data) at[p] = p;
        for (auto& p : places_)
            if (s.parts.contains(p.source)) at[p.at] = p.at;
        for (auto& [d, p] : data_)
            if (below(path, p) && !s.data.contains(p)) fail("snapshot " + s.id + " does not have " + p + "; settings are only kept from before the last update, and with snapshots made by hand");
        return longest(at, path, [&](auto& p) { return (p == "/" ? "" : p) + "/.zfs/snapshot/alm-" + s.id; });
    }
    bool loses_newer() const override { return true; }
    std::string back_to(const Snapshot& s) override {
        // ZFS goes back by giving up everything newer; only our own snapshots may go that way.
        for (auto& d : sets_) {
            if (!s.parts.contains(d)) fail("snapshot " + s.id + " does not have " + d);
            bool after = false;
            each_line(must({"zfs", "list", "-H", "-t", "snapshot", "-d", "1", "-s", "createtxg", "-o", "name", d}), [&](sv l) {
                if (after && l.find("@alm-") == sv::npos) fail("there is a newer snapshot that would be lost: " + std::string(l));
                after = after || l == d + "@alm-" + s.id;
            });
        }
        for (auto& d : sets_) must({"zfs", "rollback", "-r", d + "@alm-" + s.id});
        return "The system is as it was in snapshot " + s.id + ". Restart now: running programs still have the newer files in memory.";
    }
    std::set<std::string> packages(const Snapshot& s) override {
        std::set<std::string> r;
        for (auto& d : sets_) {
            std::string at(trim(must({"zfs", "get", "-H", "-o", "value", "mountpoint", d})));
            if (at == "legacy") at = d == sets_[0] ? "/" : "";
            std::string v = (at == "/" ? "" : at) + "/.zfs/snapshot/alm-" + s.id;
            std::string p = std::string("/var/db/pkg").starts_with(at) ? std::string("/var/db/pkg").substr(at == "/" ? 0 : at.size()) : "";
            for (auto& c : list_dir(v + p))
                for (auto& x : list_dir(v + p + "/" + c))
                    if (exists(v + p + "/" + c + "/" + x + "/PF")) r.insert(c + "/" + x);
        }
        return r;
    }

private:
    std::vector<Mount> places_;
    std::vector<std::string> sets_;
    std::map<std::string, std::string> data_; // dataset -> where it is mounted
};

// One file or directory as it was in a snapshot. The present one stays beside it. Users can write to the directories this
// works in, so no symbolic link is followed on the way, neither here nor in the snapshot.
int open_plain(int from, const std::string& p, uint64_t flags, uint64_t resolve) {
    open_how h{};
    h.flags = flags, h.resolve = resolve | RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
    return int(syscall(SYS_openat2, from, p.c_str(), &h, sizeof h));
}
struct Fd {
    int n;
    ~Fd() {
        if (n >= 0) close(n);
    }
};
std::string restore(Backend& b, const Snapshot& s, std::string path) {
    if (path.empty() || path[0] != '/') fail("which file or directory? A whole path is needed, like /home/me/.config/app");
    while (path.size() > 1 && path.ends_with("/")) path.pop_back();
    std::string base = base_name(path);
    if (base.empty() || base == "." || base == "..") fail("not a file or directory to restore: " + path);
    char* r = realpath(dir_name(path).c_str(), nullptr);
    if (!r) fail_errno(dir_name(path));
    std::string dir = r;
    free(r);
    std::string full = (dir == "/" ? "" : dir) + "/" + base;
    if (full != path) fail(path + " is really " + full + "; if you mean that, name it so");
    for (const char* d : {"/usr", "/bin", "/sbin", "/lib", "/lib64", "/boot", "/var/db"})
        if (below(full, d) || below(d, full)) fail(full + " belongs to the packages; the whole system goes back with: alm snapshots back " + s.id);
    auto [top, rest] = b.find(s, full);
    if (rest.empty()) fail(full + " is a file system of its own; name something in it");
    Fd in{open(top.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC)};
    if (in.n < 0) fail_errno("cannot open the snapshot of " + full);
    Fd old{open_plain(in.n, rest.substr(1), O_PATH | O_NOFOLLOW | O_CLOEXEC, RESOLVE_BENEATH)};
    if (old.n < 0) {
        if (errno == ENOENT || errno == ENOTDIR) fail(full + " is not in snapshot " + s.id + (below(full, "/home") || below(full, "/root") ? ": either it was not there, or it is not a setting (documents, caches and games are not kept)" : ""));
        fail_errno("cannot read " + full + " in snapshot " + s.id);
    }
    Fd at{open_plain(AT_FDCWD, dir, O_PATH | O_DIRECTORY | O_CLOEXEC, 0)};
    if (at.n < 0) fail_errno(dir);
    std::string here = "/proc/" + std::to_string(getpid()) + "/fd/" + std::to_string(at.n) + "/", kept;
    struct stat st;
    if (!fstatat(at.n, base.c_str(), &st, AT_SYMLINK_NOFOLLOW)) {
        for (int i = 1; kept.empty(); ++i) {
            std::string n = base + ".before-" + s.id + (i > 1 ? "-" + std::to_string(i) : "");
            if (!renameat2(at.n, base.c_str(), at.n, n.c_str(), RENAME_NOREPLACE)) kept = n;
            else if (errno == EBUSY || errno == EXDEV) fail(full + " is a file system of its own; name something in it");
            else if (errno != EEXIST) fail_errno("cannot move " + full + " aside");
        }
    }
    try {
        must({"cp", "-a", "--reflink=auto", "-T", "--", top + rest, here + base});
    } catch (...) {
        remove_tree(here + base);
        if (!kept.empty() && renameat2(at.n, kept.c_str(), at.n, base.c_str(), RENAME_NOREPLACE)) std::fprintf(stderr, "!!! The present one is %s/%s\n", dir.c_str(), kept.c_str());
        throw;
    }
    return full + " is as it was on " + stamp(s.time) + "." + (kept.empty() ? "" : "\nThe present one is " + (dir == "/" ? "" : dir) + "/" + kept + "; delete it when everything works.") +
           "\nA program that was using it has to be started again.";
}

// Null when the file system does not have snapshots; `why` says so when that is worth a word.
std::unique_ptr<Backend> backend(std::string& why, const std::string& wanted) {
    const char* other = getenv("ALM_MOUNTINFO"); // for tests
    auto all = read_mounts(read_file(other ? other : "/proc/self/mountinfo").value_or(""));
    auto parts = system_parts(all, why);
    if (parts.empty()) return nullptr;
    auto data = data_parts(all, parts, wanted);
    if (parts[0].type == "zfs") return std::make_unique<Zfs>(parts, data);
    // Subvolumes that nothing mounts, like the home directories that "useradd --btrfs-subvolume-home" makes.
    auto inner = [&](const std::string& p) {
        struct statfs f;
        auto* m = mount_of(all, p);
        if (!m || m->at == p || m->dev != parts[0].dev || not_data(p) || !subvolume(p) || statfs(p.c_str(), &f) || f.f_type != BTRFS_SUPER_MAGIC) return;
        if (std::any_of(data.begin(), data.end(), [&](auto& x) { return x.at == p; })) return;
        Mount x = *m;
        x.at = p, x.root.clear();
        data.push_back(x);
    };
    if (wanted != "no" && wanted != "n")
        each_word(wanted, [&](sv w) {
            std::string d(w);
            inner(d);
            for (auto& n : list_all(d)) inner(d + "/" + n);
        });
    return std::make_unique<Btrfs>(parts, data, read_file("/proc/cmdline").value_or(""), snapshot_store(all, parts[0]));
}
void prune(const Config& c, Backend& b) {
    size_t keep = size_t(std::max(1, std::atoi(c.get("ALM_SNAPSHOTS_KEEP", "10").c_str())));
    std::vector<Snapshot> v;
    for (auto& s : b.list())
        if (s.automatic && s.id != b.booted()) v.push_back(s);
    struct statvfs st;
    // What an old snapshot holds on to is only given back by deleting it.
    if (!statvfs("/", &st) && st.f_blocks && double(st.f_bavail) / double(st.f_blocks) < 0.05) keep = std::min<size_t>(keep, 3);
    for (size_t i = 0; i + keep < v.size(); ++i) b.remove(v[i]);
}
const char* const usage = R"(alm snapshots [list]          what there is
alm snapshots create [TEXT]   one more; these are never deleted by themselves
alm snapshots diff [N]        packages that are different now
alm snapshots back [N]        make the system what it was then (without N: before the last change)
alm snapshots restore N PATH  one file or directory as it was then, like the settings of a program in a home directory
alm snapshots delete N...
alm snapshots boot-menu on|off|grub|loader|limine
Before packages change, one is made by itself when the system is on btrfs or ZFS.
In make.conf: ALM_SNAPSHOTS="no" turns that off, "must" refuses to go on without; ALM_SNAPSHOTS_KEEP="10" is how many stay.
Before an update, the settings of programs in /home and /root are kept, too, once: the next update replaces them. No
documents, caches or games. "back" leaves the present ones as they are; "restore" fetches what you name.
ALM_SNAPSHOTS_DATA="/home /root /var/lib" says where to look (what is on file systems of its own); "no" turns it off.
)";
std::string data_wanted(const Config& c) { return c.get("ALM_SNAPSHOTS_DATA", "/home /root /var/lib"); }
} // namespace

std::string latest_snapshot;
bool snapshot_before(const Config& c, const std::string& why, bool update) {
    std::string want = c.get("ALM_SNAPSHOTS", "yes"), reason;
    if (want == "no" || want == "n" || getenv("ALM_TRY") || !c.root.empty()) return true;
    bool must_be = want == "must";
    try {
        auto b = backend(reason, data_wanted(c));
        if (!b) {
            if (!reason.empty()) std::fprintf(stderr, " * No snapshot: %s.\n", reason.c_str());
            else if (must_be) std::fputs(" * No snapshot: the system is neither on btrfs nor on ZFS.\n", stderr);
            return !must_be;
        }
        if (auto r = b->booted(); !r.empty())
            std::fprintf(stderr, " * This is snapshot %s, started from the boot menu. What is installed now stays in it; \"alm snapshots back %s\" makes it the system.\n", r.c_str(), r.c_str());
        Snapshot s;
        s.why = squeeze(why).substr(0, 200), s.time = std::time(nullptr), s.automatic = true;
        b->create(s, update);
        latest_snapshot = s.id;
        if (update && !s.data.empty())
            for (auto& x : b->list())
                if (x.automatic && x.id != s.id && !x.data.empty()) b->forget_data(x);
        std::fprintf(stderr, ">>> Snapshot %s of the system; \"alm snapshots back %s\" returns to it\n", s.id.c_str(), s.id.c_str());
        try {
            prune(c, *b);
        } catch (const std::exception& e) {
            std::fprintf(stderr, " * An old snapshot could not be deleted: %s\n", e.what());
        }
        return true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, " * No snapshot: %s\n", e.what());
        return !must_be;
    }
}

int snapshot_command(const std::vector<std::string>& args) {
    std::string what = args.empty() ? "list" : args[0], reason;
    if (what == "-h" || what == "--help" || what == "help") return std::fputs(usage, stdout), 0;
    if (geteuid()) fail("only root can look at snapshots");
    std::string wanted = "/home /root /var/lib";
    try {
        wanted = data_wanted(Config(""));
    } catch (const std::exception&) {} // going back has to work with broken settings, too
    auto b = backend(reason, wanted);
    if (!b) fail(reason.empty() ? "the system is neither on btrfs nor on ZFS, there are no snapshots" : reason);
    auto all = b->list();
    auto get = [&](const std::string& id) -> const Snapshot& {
        for (auto& s : all)
            if (s.id == id) return s;
        fail("there is no snapshot " + id);
    };
    auto last = [&]() -> const Snapshot& {
        if (auto r = b->booted(); !r.empty()) return get(r);
        for (size_t i = all.size(); i-- > 0;)
            if (all[i].automatic) return all[i];
        fail("there is no snapshot from before a change");
    };
    if (what == "list") {
        if (all.empty()) std::puts("No snapshots yet.");
        for (auto& s : all)
            std::printf("%5s  %s  %-9s  %s%s\n", s.id.c_str(), stamp(s.time).c_str(), s.automatic ? "automatic" : "kept", s.why.c_str(), s.id == b->booted() ? "  (running)" : "");
        return 0;
    }
    if (what == "create") {
        Snapshot s;
        s.why = args.size() > 1 ? squeeze(join({args.begin() + 1, args.end()})) : "made by hand", s.time = std::time(nullptr);
        b->create(s, true);
        std::printf("Snapshot %s\n", s.id.c_str());
        return 0;
    }
    if (what == "diff") {
        auto then = b->packages(args.size() > 1 ? get(args[1]) : last());
        std::set<std::string> now;
        for (auto& c : list_dir("/var/db/pkg"))
            for (auto& p : list_dir("/var/db/pkg/" + c))
                if (p[0] != '-' && p[0] != '.') now.insert(c + "/" + p);
        size_t n = 0;
        for (auto& p : then)
            if (!now.contains(p)) std::printf("- %s\n", p.c_str()), ++n;
        for (auto& p : now)
            if (!then.contains(p)) std::printf("+ %s\n", p.c_str()), ++n;
        if (!n) std::puts("The same packages.");
        return 0;
    }
    if (what == "back" || what == "rollback") {
        auto& s = args.size() > 1 ? get(args[1]) : last();
        std::printf("Snapshot %s, %s, %s\n", s.id.c_str(), stamp(s.time).c_str(), s.why.c_str());
        std::printf("Everything in the system goes back to that moment, settings in /etc and data in /var included.\n");
        for (auto& [at, n] : s.data) std::printf("%s stays as it is; what a newer program changed there: alm snapshots restore %s %s/...\n", at.c_str(), s.id.c_str(), at.c_str());
        if (b->loses_newer()) {
            std::string gone, kept;
            for (auto& x : all)
                if (number(x.id) > number(s.id)) (x.automatic ? gone : kept) += " " + x.id;
            std::printf("ZFS cannot keep the present state: it is lost%s.\n", (gone + kept).empty() ? "" : (", and so are the newer snapshots" + gone + kept).c_str());
            if (!kept.empty() && !isatty(0)) fail("snapshots made by hand would be lost:" + kept + "; delete them first");
        }
        std::fflush(stdout);
        if (isatty(0)) {
            std::fputs("Go back? [yes/No] ", stderr);
            std::string l;
            for (int c; (c = std::getchar()) != EOF && c != '\n';) l += char(std::tolower(c));
            if (l != "y" && l != "yes") return std::puts("Nothing was changed."), 130;
        }
        std::puts(b->back_to(s).c_str());
        return 0;
    }
    if (what == "restore" && args.size() == 3) return std::puts(restore(*b, get(args[1]), args[2]).c_str()), 0;
    if (what == "delete" && args.size() > 1) {
        for (size_t i = 1; i < args.size(); ++i) b->remove(get(args[i]));
        return 0;
    }
    if (what == "boot-menu" && args.size() == 2 && std::set<std::string>{"on", "off", "grub", "loader", "limine"}.contains(args[1])) return std::puts(b->boot_menu(args[1]).c_str()), 0;
    return std::fputs(usage, stderr), 2;
}
} // namespace rp
