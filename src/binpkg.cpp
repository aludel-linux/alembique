#include "binpkg.hpp"

#include "extras.hpp"
#include "hash.hpp"
#include "resolver.hpp"
#include "version.hpp"

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <ctime>
#include <filesystem>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

namespace rp {
static const char* const index_keys[] = {"BDEPEND", "BUILD_ID", "BUILD_TIME", "CHOST", "DEFINED_PHASES", "DEPEND", "DESCRIPTION", "EAPI", "IDEPEND",
                                         "IUSE", "KEYWORDS", "LICENSE", "PDEPEND", "PROPERTIES", "PROVIDES", "RDEPEND", "REQUIRES", "RESTRICT",
                                         "SIZE", "SLOT", "USE", "repository"};

// A line of a block in the list of packages.
static std::string value_in(sv block, sv key) {
    std::string r;
    each_line(block, [&](sv l) {
        if (l.starts_with(key) && l.substr(key.size()).starts_with(": ")) r = l.substr(key.size() + 2);
    });
    return r;
}
static std::vector<std::string> blocks_of(const std::string& text) {
    std::vector<std::string> blocks;
    for (size_t i = 0; i < text.size();) {
        size_t e = std::min(text.find("\n\n", i), text.size());
        std::string b = text.substr(i, e - i);
        while (b.starts_with("\n")) b.erase(0, 1);
        while (b.ends_with("\n")) b.pop_back();
        if (!b.empty()) blocks.push_back(b);
        i = e + 2;
    }
    return blocks;
}
// What the list says about a package; nothing when the file is gone.
static std::map<std::string, std::string> entry_for(const std::string& dir, const std::string& rel, const std::map<std::string, std::string>& meta) {
    std::map<std::string, std::string> e;
    struct stat st;
    if (stat((dir + "/" + rel).c_str(), &st)) return e;
    for (const char* k : index_keys)
        if (auto it = meta.find(k); it != meta.end()) {
            std::string v = squeeze(it->second);
            if (!v.empty() && !(std::string(k) == "SLOT" && v == "0")) e[k] = v;
        }
    e["CPV"] = meta.at("CPV"), e["PATH"] = rel;
    e["SIZE"] = std::to_string(st.st_size), e["MTIME"] = std::to_string(st.st_mtime);
    if (e.contains("repository")) e["REPO"] = e["repository"], e.erase("repository");
    return e;
}
// The list with these packages in it; what it said about the same files goes.
static std::string with_entries(const std::string& old, const std::vector<std::map<std::string, std::string>>& add, const Config& cfg) {
    auto blocks = blocks_of(old);
    if (blocks.empty()) blocks.push_back("");
    std::set<std::string> paths;
    for (auto& e : add)
        if (!e.empty()) paths.insert(e.at("PATH"));
    blocks.erase(std::remove_if(blocks.begin() + 1, blocks.end(), [&](auto& b) { return paths.contains(value_in(b, "PATH")); }), blocks.end());
    for (auto& e : add) {
        std::string b;
        for (auto& [k, v] : e) b += k + ": " + v + "\n";
        if (b.empty()) continue;
        b.pop_back();
        blocks.push_back(b);
    }
    std::vector<std::pair<std::string, std::string>> sorted;
    for (size_t i = 1; i < blocks.size(); ++i) sorted.emplace_back(value_in(blocks[i], "CPV"), std::move(blocks[i]));
    std::stable_sort(sorted.begin(), sorted.end(), [](auto& a, auto& b) { return a.first < b.first; });
    std::map<std::string, std::string> head;
    each_line(blocks[0], [&](sv l) {
        if (size_t c = l.find(": "); c != sv::npos) head[std::string(l.substr(0, c))] = l.substr(c + 2);
    });
    for (const char* k : {"ACCEPT_KEYWORDS", "ACCEPT_LICENSE", "CBUILD", "CHOST", "CONFIG_PROTECT", "CONFIG_PROTECT_MASK", "FEATURES", "GENTOO_MIRRORS",
                          "IUSE_IMPLICIT", "USE", "USE_EXPAND", "USE_EXPAND_HIDDEN", "USE_EXPAND_IMPLICIT", "USE_EXPAND_UNPREFIXED"})
        if (auto v = squeeze(cfg.get(k)); !v.empty()) head[k] = v;
    head["PACKAGES"] = std::to_string(sorted.size());
    head["TIMESTAMP"] = std::to_string(std::time(nullptr));
    head["VERSION"] = "0";
    std::string text;
    for (auto& [k, v] : head) text += k + ": " + v + "\n";
    for (auto& [cpv, b] : sorted) text += "\n" + b + "\n";
    return text + "\n";
}

BinStore::BinStore(const Context& c) : ctx_(c), dir_(c.cfg.host(c.cfg.get("PKGDIR", "/var/cache/binpkgs"))) {}

void BinStore::read_index(const std::string& text, const std::string& base, int priority, bool strict) {
    // A header, then one block per package; values the header gives are defaults for all.
    std::map<std::string, std::string> head, cur;
    bool in_head = true;
    auto flush = [&] {
        if (cur.empty()) return;
        if (in_head) {
            head = std::move(cur), in_head = false;
        } else if (cur.contains("CPV")) {
            for (const char* k : {"CHOST", "repository"})
                if (!cur.contains(k) && head.contains(k)) cur[k] = head[k];
            if (cur.contains("REPO")) cur["repository"] = cur["REPO"];
            std::string path = cur.contains("PATH") ? cur["PATH"] : cur["CPV"] + ".tbz2";
            std::string root = cur.contains("BASE_URI") ? cur["BASE_URI"] : base;
            std::string cpv = cur["CPV"];
            // Somebody deleted the file, but not its line in the list: then there is no such package.
            if (std::string file = root + "/" + path; root.starts_with("/") && !exists(file)) return cur.clear();
            Item it{std::move(cur), root + "/" + path, priority, strict};
            items_[cpv].push_back(std::move(it));
            ++n_;
        }
        cur.clear();
    };
    each_line(text, [&](sv l) {
        if (l.empty()) return flush();
        size_t c = l.find(": ");
        if (c != sv::npos) cur[std::string(l.substr(0, c))] = l.substr(c + 2);
        else if (l.ends_with(":")) cur[std::string(l.substr(0, l.size() - 1))];
    });
    flush();
}
void BinStore::load_local() {
    const std::string file = dir_ + "/Packages";
    auto text = read_file(file);
    if (auto found = strays(text.value_or("")); !found.empty()) {
        // Kept, so they are read only once; without the right to write they count for this run.
        if (!access(dir_.c_str(), W_OK) && (!text || !access(file.c_str(), W_OK))) index(found), text = read_file(file);
        else text = with_entries(text.value_or(""), found, ctx_.cfg);
    }
    if (text) read_index(*text, dir_, 1000000);
}
static bool yes(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s == "true" || s == "yes";
}
void BinStore::get_keys() const {
    const std::string helper = ctx_.cfg.get("PORTAGE_TRUST_HELPER");
    auto w = words(helper);
    if (w.empty()) return;
    Spawn s;
    s.argv.assign(w.begin(), w.end());
    s.out = 2;
    if (access(s.argv[0].c_str(), X_OK)) std::fprintf(stderr, "%s is not here, so the keys for binary packages are not prepared (app-portage/getuto)\n", s.argv[0].c_str());
    else if (int e = run(s)) std::fprintf(stderr, "%s failed (%d); the keys for binary packages may be missing or old\n", s.argv[0].c_str(), e);
}
void BinStore::load_remote(Fetcher& f, bool install) {
    std::map<std::string, std::map<std::string, std::string>> hosts;
    std::string name;
    for (auto& l : ctx_.cfg.lines(ctx_.cfg.host("/etc/portage/binrepos.conf"))) {
        if (l[0] == '[') name = l.substr(1, l.find(']') - 1);
        else if (size_t e = l.find('='); e != std::string::npos) hosts[name][std::string(trim(sv(l).substr(0, e)))] = trim(sv(l).substr(e + 1));
    }
    each_word(ctx_.cfg.get("PORTAGE_BINHOST"), [&](sv w) { hosts[std::string(w)]["sync-uri"] = w; });
    if (install && ctx_.root && !hosts.empty()) {
        // Signed packages are always checked, so without any keys none could be installed.
        const std::string features = ctx_.cfg.get("FEATURES");
        auto fs = words(features);
        bool need = std::find(fs.begin(), fs.end(), "binpkg-request-signature") != fs.end() ||
                    access((ctx_.cfg.get("BINPKG_GPG_VERIFY_GPG_HOME", "/etc/portage/gnupg") + "/pubring.kbx").c_str(), F_OK);
        for (auto& [n, h] : hosts) need = need || yes(h["verify-signature"]);
        if (need) get_keys();
    }
    for (auto& [n, h] : hosts) {
        std::string uri = h["sync-uri"];
        while (uri.ends_with("/")) uri.pop_back();
        if (uri.empty()) continue;
        int prio = std::atoi(h["priority"].c_str());
        bool verify = yes(h["verify-signature"]);
        if (uri.starts_with("file://") || uri.starts_with("/")) {
            std::string p = uri.starts_with("/") ? uri : uri.substr(7);
            if (auto t = read_file(p + "/Packages")) read_index(*t, p, prio, verify);
            else warnings.push_back("no Packages in " + p);
            continue;
        }
        // The same place Portage keeps its copy in.
        std::string rest = uri.substr(uri.find("://") + 3), at = ctx_.cfg.host("/var/cache/edb/binhost/") + rest, file = at + "/Packages";
        struct stat st;
        long ttl = 3600;
        auto t = read_file(file);
        if (t) each_line(t->substr(0, t->find("\n\n")), [&](sv l) {
            if (l.starts_with("TTL: ")) ttl = std::atol(std::string(l.substr(5)).c_str());
        });
        if (ctx_.root && (stat(file.c_str(), &st) || st.st_mtime + ttl < std::time(nullptr))) {
            make_dirs(at);
            std::string part = ctx_.distdir() + "/.alm-packages-" + std::to_string(getpid());
            make_dirs(ctx_.distdir());
            unlink(part.c_str());
            if (f.download(uri + "/Packages", part) && ("\n" + read_file(part).value_or("")).find("\nPACKAGES: ") != std::string::npos) {
                t = read_file(part);
                write_file(file, *t, 0644);
            } else warnings.push_back("could not get the package list of " + uri + (t ? ", using the one from before" : ""));
            unlink(part.c_str());
        }
        if (t) read_index(*t, uri, prio, verify);
    }
}

std::map<std::string, std::vector<std::string>> BinStore::preferred;
std::vector<Pkg> BinStore::all_of(sv cp) const {
    std::vector<Pkg> r;
    std::string from = std::string(cp) + "-";
    for (auto it = items_.lower_bound(from); it != items_.end() && it->first.starts_with(from); ++it) {
        auto pv = split_pf(sv(it->first).substr(cp.find('/') + 1));
        if (!pv || pv->first != cp.substr(cp.find('/') + 1)) continue;
        auto num = [](const Item& x, const char* k) { return x.data.contains(k) ? std::atoll(x.data.at(k).c_str()) : 0; };
        auto wish = preferred.find(it->first);
        auto fits = [&](const Item& x) {
            if (wish == preferred.end()) return false;
            std::string on = " " + (x.data.contains("USE") ? squeeze(x.data.at("USE")) : "") + " ";
            return std::all_of(wish->second.begin(), wish->second.end(), [&](auto& f) { return (f[0] != '-') == (on.find(" " + f.substr(f[0] == '-') + " ") != std::string::npos); });
        };
        // Every build, as they may differ in their flags; the best one first.
        std::vector<const Item*> builds;
        for (auto& i : it->second)
            if (!i.data.contains("CHOST") || i.data.at("CHOST") == ctx_.cfg.get("CHOST")) builds.push_back(&i);
        auto rank = [&](const Item* x) { return std::tuple(fits(*x), x->priority, num(*x, "BUILD_TIME"), num(*x, "BUILD_ID")); };
        std::stable_sort(builds.begin(), builds.end(), [&](auto* x, auto* y) { return rank(x) > rank(y); });
        for (auto* best : builds) {
            Pkg& p = r.emplace_back();
            p.ver = pv->second;
            p.binary = best->where;
            for (auto& [k, v] : best->data) p.data += k + "=" + v + "\n";
            if (!best->data.contains("SLOT")) p.data += "SLOT=0\n";
            if (!best->data.contains("KEYWORDS")) p.data += "KEYWORDS=" + ctx_.cfg.arch + "\n";
            if (auto x = best->data.find("repository"); x != best->data.end()) p.repo = ctx_.cfg.repo_index(x->second);
        }
    }
    std::stable_sort(r.begin(), r.end(), [](auto& a, auto& b) { return vercmp(a.ver, b.ver) > 0; });
    return r;
}

const Dep& BinStore::dep_of(sv text) const {
    auto [it, fresh] = deps_.try_emplace(std::string(text));
    if (fresh) it->second = parse_dep(it->first);
    return it->second;
}
void BinStore::find_for(Pkg& p, const Installed& inst, Tree& tree, bool respect_use) const {
    if (p.prebuilt) return;
    auto it = items_.find(p.cpv());
    if (it == items_.end()) return;
    std::set<std::string> want;
    for (auto& f : p.flags)
        if (f.on) want.emplace(f.name);
    const Item* best = nullptr;
    for (auto& i : it->second) {
        auto get = [&](const char* k) {
            auto x = i.data.find(k);
            return x == i.data.end() ? sv{} : sv(x->second);
        };
        if (std::find(p.refused.begin(), p.refused.end(), i.where) != p.refused.end()) continue;
        if (!get("repository").empty() && get("repository") != ctx_.cfg.repo_name(p)) continue;
        if (!get("CHOST").empty() && get("CHOST") != ctx_.cfg.get("CHOST")) continue;
        sv slot = get("SLOT").empty() ? sv("0") : get("SLOT"), sub = slot; // 0 and 0/0 are the same
        if (auto x = slot.find('/'); x != sv::npos) sub = slot.substr(x + 1), slot = slot.substr(0, x);
        if (slot != p.slot || sub != p.subslot) continue;
        if (respect_use) {
            std::set<std::string> have;
            each_word(get("USE"), [&](sv w) {
                if (p.flag(w)) have.emplace(w);
            });
            bool same = have == want;
            if (!i.data.contains("IUSE")) // short entries only list what is on
                same = std::all_of(want.begin(), want.end(), [&](auto& f) { return have.contains(f); }) && have.size() == want.size();
            if (!same) continue;
        }
        // What it needs has to exist still: what it was linked against, and versions the ebuild does not ask for.
        bool ok = true;
        for (const char* k : {"RDEPEND", "PDEPEND"}) {
            const Dep& d = dep_of(get(k));
            auto there = [&](const Atom& a, bool any_subslot) {
                auto fits = [&](Pkg* q) { return a.matches_version(q->ver) && (any_subslot ? a.slot.empty() || a.slot == q->slot : a.matches_slot(q->slot, q->subslot)); };
                auto &x = inst.versions(a.cp), &y = tree.versions(a.cp);
                return std::any_of(x.begin(), x.end(), fits) || std::any_of(y.begin(), y.end(), [&](Pkg* q) { return ctx_.cfg.is_visible(*q) && fits(q); });
            };
            for (auto& a : d.atoms)
                if (!a.blocker && a.slot_op == '=' && !a.subslot.empty()) ok = ok && there(a, false);
            children(d, 0, [&](uint32_t n) {
                if (d.nodes[n].kind == DepNode::Leaf && !d.atoms[d.nodes[n].atom].blocker) ok = ok && there(d.atoms[d.nodes[n].atom], true);
            });
        }
        if (!ok) continue;
        auto newer = [&](const Item& a, const Item& b) {
            if (a.priority != b.priority) return a.priority > b.priority;
            auto t = [](const Item& x) { return x.data.contains("BUILD_TIME") ? std::atoll(x.data.at("BUILD_TIME").c_str()) : 0; };
            return t(a) > t(b);
        };
        if (!best || newer(i, *best)) best = &i;
    }
    if (!best) return;
    p.binary = best->where;
    p.packed = {};
    for (auto [c, k] : {std::pair(RDEPEND, "RDEPEND"), std::pair(PDEPEND, "PDEPEND"), std::pair(IDEPEND, "IDEPEND")})
        if (auto x = best->data.find(k); x != best->data.end() || best->data.contains("BUILD_TIME")) p.packed[c] = &dep_of(x == best->data.end() ? sv{} : sv(x->second));
    if (!respect_use) // its flags are the ones that count then
        for (auto& f : p.flags) f.on = false;
    if (!respect_use)
        each_word(best->data.contains("USE") ? sv(best->data.at("USE")) : sv{}, [&](sv w) {
            for (auto& f : p.flags)
                if (f.name == w) f.on = true;
        });
}

static std::string packer(const Config& cfg, std::string& suffix) {
    std::string c = cfg.get("BINPKG_COMPRESS", "zstd"), flags = cfg.get("BINPKG_COMPRESS_FLAGS");
    static const std::map<std::string, std::pair<const char*, const char*>> known{
        {"bzip2", {"bzip2", ".bz2"}}, {"gzip", {"gzip", ".gz"}}, {"lz4", {"lz4", ".lz4"}},   {"xz", {"xz -T0", ".xz"}},
        {"zstd", {"zstd -T0", ".zst"}}, {"lzop", {"lzop", ".lzo"}}, {"lzip", {"lzip", ".lz"}}, {"none", {"", ""}}};
    auto it = known.find(c);
    if (it == known.end()) fail("BINPKG_COMPRESS=" + c + " is not known");
    suffix = it->second.second;
    std::string r = it->second.first;
    return r.empty() || flags.empty() ? r : r + " " + flags;
}
static void put32(std::string& s, uint32_t v) {
    for (int k = 24; k >= 0; k -= 8) s += char(v >> k);
}
static uint32_t get32(sv s, size_t i) {
    uint32_t v = 0;
    for (int k = 0; k < 4; ++k) v = v << 8 | static_cast<unsigned char>(s.at(i + k));
    return v;
}

// The part with the values at the end of a package of the old format. `at`: where it begins in `t`, which may be only the end of the file.
static std::map<std::string, std::string> xpak(sv t, const std::string& file, size_t& at) {
    std::map<std::string, std::string> r;
    size_t n = get32(t, t.size() - 8);
    if (n < 32 || n + 8 > t.size()) fail(file + " is damaged");
    at = t.size() - 8 - n;
    sv x = t.substr(at, n);
    if (!x.starts_with("XPAKPACK") || !x.ends_with("XPAKSTOP")) fail(file + " is damaged");
    size_t il = get32(x, 8), dl = get32(x, 12);
    if (16 + il + dl + 8 != n) fail(file + " is damaged");
    sv idx = x.substr(16, il), data = x.substr(16 + il, dl);
    for (size_t i = 0; i + 4 <= idx.size();) {
        size_t l = get32(idx, i);
        if (i + 12 + l > idx.size()) fail(file + " is damaged");
        std::string name(idx.substr(i + 4, l));
        size_t off = get32(idx, i + 4 + l), len = get32(idx, i + 8 + l);
        if (off + len > data.size() || name.find('/') != std::string::npos || name.empty()) fail(file + " is damaged");
        r[name] = data.substr(off, len);
        i += 12 + l;
    }
    return r;
}
// What a package says about itself, without unpacking its files. Whether its signature is good is looked at when it is installed.
static std::map<std::string, std::string> meta_of(const std::string& file) {
    std::map<std::string, std::string> r;
    if (!file.ends_with(".gpkg.tar")) {
        int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
        struct Close {
            int fd;
            ~Close() { close(fd); }
        } done{fd};
        struct stat st;
        std::string end(8, 0);
        if (fd < 0 || fstat(fd, &st) || st.st_size < 40 || pread(fd, end.data(), 8, st.st_size - 8) != 8 || !end.ends_with("STOP")) fail(file + " is not a binary package");
        size_t n = size_t(get32(end, 0)) + 8, at;
        if (n > size_t(st.st_size)) fail(file + " is damaged");
        end.resize(n);
        if (pread(fd, end.data(), n, st.st_size - off_t(n)) != ssize_t(n)) fail("cannot read " + file);
        return xpak(end, file, at);
    }
    const char* base = getenv("TMPDIR");
    struct Temp {
        std::string dir;
        ~Temp() { remove_tree(dir); }
    } tmp{std::string(base && *base ? base : "/tmp") + "/alm-look-XXXXXX"};
    if (!mkdtemp(tmp.dir.data())) fail_errno("cannot make " + tmp.dir);
    auto tar = [&](std::vector<std::string> args) {
        Spawn s;
        s.argv = {"tar", "--no-same-owner"};
        s.argv.insert(s.argv.end(), args.begin(), args.end());
        const int quiet = open("/dev/null", O_WRONLY | O_CLOEXEC); // one line about a damaged file is enough
        s.err = quiet;
        const int r = run(s);
        if (quiet >= 0) close(quiet);
        if (r) fail(file + " is not a binary package");
    };
    make_dirs(tmp.dir + "/m");
    // It comes before the files, so nothing big is read.
    tar({"-xf", file, "-C", tmp.dir, "--strip-components=1", "--occurrence=1", "--wildcards", "*/metadata.tar*"});
    for (auto& n : list_all(tmp.dir))
        if (n.starts_with("metadata.tar") && !n.ends_with(".sig")) tar({"-xf", tmp.dir + "/" + n, "-C", tmp.dir + "/m", "--strip-components=1"});
    for (auto& n : list_all(tmp.dir + "/m")) {
        struct stat st;
        if (std::string p = tmp.dir + "/m/" + n; !lstat(p.c_str(), &st) && S_ISREG(st.st_mode)) r[n] = read_file(p).value_or("");
    }
    return r;
}

// Packages that somebody put into PKGDIR, or changed there, and the list does not know. emerge looks for them, too. Their digests are
// not computed: that would mean reading them all.
std::vector<BinStore::Listed> BinStore::strays(const std::string& list) {
    std::map<std::string, std::pair<std::string, std::string>> known; // when changed and how big
    for (auto& b : blocks_of(list)) {
        std::string p = value_in(b, "PATH"), c = value_in(b, "CPV");
        if (!c.empty()) known[p.empty() ? c + ".tbz2" : p] = {value_in(b, "MTIME"), value_in(b, "SIZE")};
    }
    const std::string features = " " + squeeze(ctx_.cfg.get("FEATURES")) + " ";
    const bool must_be_signed = features.find(" binpkg-request-signature ") != std::string::npos;
    std::vector<std::string> files;
    std::error_code ec;
    using walk = std::filesystem::recursive_directory_iterator;
    for (walk i(dir_, std::filesystem::directory_options::skip_permission_denied, ec), end; !ec && i != end; i.increment(ec)) {
        const std::string p = i->path().string();
        struct stat st;
        if (!p.ends_with(".gpkg.tar") && !p.ends_with(".xpak") && !p.ends_with(".tbz2")) continue;
        if (lstat(p.c_str(), &st) || !S_ISREG(st.st_mode)) continue;
        std::string rel = p.substr(dir_.size());
        rel.erase(0, rel.find_first_not_of('/'));
        if (auto k = known.find(rel); k != known.end()) { // what the list leaves open counts as right
            const auto& [time, size] = k->second;
            if ((time.empty() || time == std::to_string(st.st_mtime)) && (size.empty() || size == std::to_string(st.st_size))) continue;
        }
        files.push_back(rel);
    }
    std::sort(files.begin(), files.end());
    std::vector<Listed> r;
    if (files.size() > 20) std::fprintf(stderr, ">>> Looking at %zu binary packages that are new in %s\n", files.size(), dir_.c_str());
    for (auto& rel : files) {
        const std::string file = dir_ + "/" + rel, name = base_name(rel), dir = dir_name(rel);
        try {
            const bool gpkg = name.ends_with(".gpkg.tar"), old = name.ends_with(".tbz2");
            if (!gpkg && must_be_signed) fail(file + " has the old format, which cannot be signed, and binpkg-request-signature asks for that");
            auto m = meta_of(file);
            auto get = [&](const char* k) { return std::string(trim(m[k])); };
            const std::string pf = get("PF"), cat = get("CATEGORY"), stem = name.substr(0, name.size() - (gpkg ? 9 : 5));
            if (pf.empty() || cat.empty() || get("SLOT").empty()) fail(file + " does not say what it is");
            auto a = parse_atom("=" + cat + "/" + pf);
            if (!a) fail(file + ": " + cat + "/" + pf + " is no name of a package");
            // The name says what is inside: PF, or PF-NUMBER below a directory for the package.
            const std::string number = stem.starts_with(pf + "-") ? stem.substr(pf.size() + 1) : "";
            const bool counted = !old && !number.empty() && number.find_first_not_of("0123456789") == std::string::npos;
            if (counted ? dir != a->cp : (stem != pf || name.ends_with(".xpak") || (dir != cat && dir != "All")))
                fail(file + " holds " + cat + "/" + pf + ", which belongs into " + (gpkg ? cat + "/" + pf + ".gpkg.tar or " + a->cp + "/" + pf + "-1.gpkg.tar" : cat + "/" + pf + ".tbz2"));
            if (auto id = get("BUILD_ID"); id.find_first_not_of("0123456789") != std::string::npos) fail(file + " has the wrong BUILD_ID " + id);
            m["CPV"] = cat + "/" + pf;
            if (auto e = entry_for(dir_, rel, m); !e.empty()) r.push_back(std::move(e));
        } catch (const std::exception& e) {
            warnings.push_back(std::string("left out: ") + e.what());
        }
    }
    return r;
}

std::string BinStore::create(Job& j, const std::string& into) {
    const Config& cfg = ctx_.cfg;
    std::string cat(j.pkg.category()), pn(j.pkg.pn()), pf = j.pkg.pf(), format = cfg.get("BINPKG_FORMAT", "gpkg");
    bool multi = into.empty() && j.has("binpkg-multi-instance"), gpkg = !into.empty() || format != "xpak";
    std::string ext = gpkg ? ".gpkg.tar" : multi ? ".xpak" : ".tbz2", rel;
    std::lock_guard g(lock_);
    int id = 0;
    if (multi) {
        do rel = cat + "/" + pn + "/" + pf + "-" + std::to_string(++id) + ext;
        while (exists(dir_ + "/" + rel));
        write_file(j.info + "/BUILD_ID", std::to_string(id) + "\n", 0644);
    } else rel = cat + "/" + pf + ext;
    std::string out = into.empty() ? dir_ + "/" + rel : into + "/" + pf + ext, suffix, comp = packer(cfg, suffix), tmp = j.dir + "/.binpkg";
    make_dirs(dir_name(out));
    remove_tree(tmp);
    std::string top = tmp + "/" + pf + (multi ? "-" + std::to_string(id) : "");
    make_dirs(top);
    auto tar = [&](std::vector<std::string> args) {
        std::vector<std::string> c{"tar", "--numeric-owner"};
        c.insert(c.end(), args.begin(), args.end());
        if (run(c)) fail("tar failed while packing " + j.pkg.cpv());
    };
    std::vector<std::string> pack;
    if (!comp.empty()) pack = {"--use-compress-program=" + comp};
    auto with = [&](std::vector<std::string> a) {
        a.insert(a.begin(), pack.begin(), pack.end());
        tar(a);
    };
    std::map<std::string, std::string> meta;
    std::vector<std::string> names;
    for (auto& n : list_all(j.info)) {
        meta[n] = read_file(j.info + "/" + n).value_or("");
        names.push_back("build-info/" + n);
    }
    if (gpkg) {
        write_file(top + "/gpkg-1", "", 0644);
        std::vector<std::string> a{"--format=ustar", "--transform=s,^build-info,metadata,", "-C", j.dir, "-cf", top + "/metadata.tar" + suffix};
        a.insert(a.end(), names.begin(), names.end());
        with(a);
        with({"--format=posix", "--pax-option=delete=atime,delete=ctime", "--xattrs", "--xattrs-include=*", "-C", j.dir, "-cf", top + "/image.tar" + suffix, "image"});
        std::string manifest;
        for (std::string f : {std::string("gpkg-1"), "metadata.tar" + suffix, "image.tar" + suffix}) {
            auto d = digest_file(top + "/" + f, BLAKE2B | SHA512);
            if (!d) fail("cannot read back " + f);
            manifest += "DATA " + f + " " + std::to_string(d->size) + " BLAKE2B " + d->blake2b + " SHA512 " + d->sha512 + "\n";
        }
        write_file(top + "/Manifest", manifest, 0644);
        std::string b = base_name(top);
        tar({"--format=ustar", "-C", tmp, "-cf", tmp + "/out", b + "/gpkg-1", b + "/metadata.tar" + suffix, b + "/image.tar" + suffix, b + "/Manifest"});
    } else {
        with({"--format=posix", "--pax-option=delete=atime,delete=ctime", "--xattrs", "--xattrs-include=*", "-C", j.image, "-cf", tmp + "/out", "."});
        std::string idx, data;
        for (auto& [k, v] : meta) {
            put32(idx, k.size()), idx += k, put32(idx, data.size()), put32(idx, v.size());
            data += v;
        }
        std::string x = "XPAKPACK";
        put32(x, idx.size()), put32(x, data.size());
        x += idx + data + "XPAKSTOP";
        size_t n = x.size();
        put32(x, n), x += "STOP";
        append_file(tmp + "/out", x);
    }
    chmod((tmp + "/out").c_str(), 0644);
    struct stat st;
    if (stat((tmp + "/out").c_str(), &st)) fail_errno("no package was written");
    clone_file(tmp + "/out", out + ".partial", st);
    if (rename((out + ".partial").c_str(), out.c_str())) fail_errno("cannot keep " + out);
    remove_tree(tmp);
    if (!into.empty()) return out;
    meta["CPV"] = j.pkg.cpv();
    auto e = entry_for(dir_, rel, meta);
    if (e.empty()) return out;
    e["MD5"] = md5_file(out);
    Spawn s;
    s.argv = {"sha1sum", out};
    if (auto r = capture(s); !r.status) e["SHA1"] = r.out.substr(0, r.out.find(' '));
    index({e});
    return out;
}

namespace {
struct Gone { // a file that goes away with the block; a lock's goes while the lock is still held
    std::string file;
    ~Gone() { unlink(file.c_str()); }
};
} // namespace
void BinStore::index(const std::vector<Listed>& add) {
    std::string file = dir_ + "/Packages";
    const std::string lock_file = dir_ + "/.Packages.portage_lockfile";
    Lock lock(lock_file);
    Gone gone{lock_file};
    write_file(file, with_entries(read_file(file).value_or(""), add, ctx_.cfg), 0644);
    if ((" " + squeeze(ctx_.cfg.get("FEATURES")) + " ").find(" compress-index ") != std::string::npos) run({"gzip", "-9kf", file});
}

void BinStore::unpack(const std::string& file, Job& j) const {
    auto tar = [&](std::vector<std::string> c) {
        c.insert(c.begin(), {"tar", "--numeric-owner"});
        if (run(c)) fail("cannot unpack " + file);
    };
    remove_tree(j.image), make_dirs(j.image);
    remove_tree(j.info), make_dirs(j.info);
    std::vector<std::string> attrs{"--xattrs", "--xattrs-include=*", "-p"};
    if (file.ends_with(".gpkg.tar")) {
        std::string tmp = j.dir + "/.binpkg";
        remove_tree(tmp), make_dirs(tmp);
        tar({"-xf", file, "-C", tmp, "--strip-components=1"});
        // Everything in the container has to be listed with its digests, and the other way round.
        std::set<std::string> listed;
        std::string bad;
        auto m = read_file(tmp + "/Manifest");
        if (!m) fail(file + " has no Manifest");
        bool is_signed = m->starts_with("-----BEGIN PGP SIGNED MESSAGE-----");
        if ((is_signed || j.has("binpkg-request-signature")) && !j.has("binpkg-ignore-signature")) m = signed_manifest(file, tmp, "binpkg-request-signature");
        each_line(*m, [&](sv l) {
            auto w = words(l);
            if (w.size() < 5 || w[0] != "DATA") return;
            ManifestEntry e;
            e.size = std::strtoull(std::string(w[2]).c_str(), nullptr, 10);
            for (size_t i = 3; i + 1 < w.size(); i += 2) e.sums[std::string(w[i])] = w[i + 1];
            std::string n(w[1]);
            listed.insert(n);
            if (n.find('/') != std::string::npos) bad = n + ": bad name";
            else if (auto why = check_file(tmp + "/" + n, e); !why.empty()) bad = n + ": " + why;
        });
        std::string image, meta;
        for (auto& n : list_all(tmp)) {
            if (n != "Manifest" && !listed.contains(n)) bad = n + " is not in the Manifest";
            if (n.starts_with("image.tar") && !n.ends_with(".sig")) image = tmp + "/" + n;
            if (n.starts_with("metadata.tar") && !n.ends_with(".sig")) meta = tmp + "/" + n;
        }
        if (bad.empty() && (image.empty() || meta.empty() || !listed.contains("gpkg-1"))) bad = "parts are missing";
        if (!bad.empty()) fail(file + ": " + bad);
        tar({"-xf", meta, "-C", j.info, "--strip-components=1", "--no-same-owner"});
        std::vector<std::string> c{"-xf", image, "-C", j.image, "--strip-components=1"};
        c.insert(c.end(), attrs.begin(), attrs.end());
        tar(c);
        remove_tree(tmp);
    } else {
        if (j.has("binpkg-request-signature") && !j.has("binpkg-ignore-signature")) fail(file + " has the old format, which cannot be signed, and binpkg-request-signature asks for that");
        auto t = read_file(file);
        if (!t || t->size() < 32 || !t->ends_with("STOP")) fail(file + " is not a binary package");
        size_t at = 0;
        for (auto& [name, v] : xpak(*t, file, at)) write_file(j.info + "/" + name, v, 0644);
        write_file(j.dir + "/.image", sv(*t).substr(0, at), 0600);
        std::vector<std::string> c{"-xf", j.dir + "/.image", "-C", j.image};
        c.insert(c.end(), attrs.begin(), attrs.end());
        tar(c);
        unlink((j.dir + "/.image").c_str());
    }
    std::string pf(trim(read_file(j.info + "/PF").value_or(""))), cat(trim(read_file(j.info + "/CATEGORY").value_or("")));
    if (pf != j.pkg.pf() || cat != j.pkg.category()) fail(file + " holds " + cat + "/" + pf);
    write_file(j.info + "/BINPKGMD5", md5_file(file) + "\n", 0644);
    unlink((j.info + "/CONTENTS").c_str());
}

// The Manifest of an unpacked package, once its signature is known to be good; whoever asks for one is named in the message.
std::string BinStore::signed_manifest(const std::string& file, const std::string& dir, const std::string& who) const {
    std::string name = dir + "/Manifest", plain = name + ".plain";
    if (!read_file(name).value_or("").starts_with("-----BEGIN PGP SIGNED MESSAGE-----")) fail(file + " is not signed, and " + who + " asks for that");
    Spawn s;
    std::string home = ctx_.cfg.get("BINPKG_GPG_VERIFY_GPG_HOME", "/etc/portage/gnupg");
    s.argv = {"gpg", "--homedir", home, "--batch", "--no-tty", "--status-fd", "1", "--output", plain, "--verify", name};
    // What gpg says about it is only of interest when something is wrong; hundreds of good signatures are not.
    const std::string said = name + ".said";
    int fd = open(said.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    s.err = fd < 0 ? 2 : fd;
    auto r = capture(s);
    if (fd >= 0) close(fd);
    bool good = !r.status && r.out.find("[GNUPG:] GOODSIG") != std::string::npos && r.out.find("[GNUPG:] VALIDSIG") != std::string::npos &&
                (r.out.find("[GNUPG:] TRUST_FULLY") != std::string::npos || r.out.find("[GNUPG:] TRUST_ULTIMATE") != std::string::npos);
    auto text = read_file(plain);
    if (!good || !text) std::fputs(read_file(said).value_or("").c_str(), stderr);
    unlink(said.c_str());
    if (!good || !text) fail("the signature of " + file + " is not valid, or its key is not trusted in " + home);
    unlink(plain.c_str());
    return *text;
}

std::string BinStore::bring(const std::string& where, Fetcher& f, const std::string& log) {
    const Item* item = nullptr;
    bool strict = false; // by the binhost whose list named it: that list may point anywhere
    for (auto& [cpv, v] : items_)
        for (auto& i : v)
            if (i.where == where) item = &i, strict = strict || i.strict;
    auto check = [&](const std::string& file, const std::string& look) {
        struct Clean {
            std::string dir;
            ~Clean() { remove_tree(dir); }
        } clean{look};
        if (!where.ends_with(".gpkg.tar")) fail(where + " has the old format, which cannot be signed, and verify-signature of its binhost asks for that");
        remove_tree(look), make_dirs(look);
        Spawn s;
        s.argv = {"tar", "-xf", file, "-C", look, "--strip-components=1", "--no-same-owner", "--wildcards", "*/Manifest"};
        if (run(s)) fail(where + " cannot be unpacked");
        signed_manifest(where, look, "verify-signature of its binhost");
    };
    if (where.starts_with("/")) {
        if (strict) check(where, ctx_.distdir() + "/.alm-look-" + std::to_string(getpid()));
        return where;
    }
    if (!item) fail("no such binary package: " + where);
    std::string to = dir_ + "/" + item->data.at("PATH");
    auto good = [&](const std::string& p) {
        struct stat st;
        if (stat(p.c_str(), &st)) return false;
        if (auto s = item->data.find("SIZE"); s != item->data.end() && std::to_string(st.st_size) != s->second) return false;
        auto m = item->data.find("MD5");
        return m == item->data.end() || md5_file(p) == m->second;
    };
    if (good(to)) return to;
    make_dirs(dir_name(to));
    std::string part = ctx_.distdir() + "/" + base_name(to) + ".partial";
    make_dirs(ctx_.distdir());
    Lock one(part + ".portage_lockfile"); // the same package may be on its way already, ahead of its turn or for another alm
    Gone gone{part + ".portage_lockfile"}, gone_too{part};
    if (good(to)) return to;
    unlink(part.c_str());
    uint64_t expected = 0;
    if (auto s = item->data.find("SIZE"); s != item->data.end()) expected = std::strtoull(s->second.c_str(), nullptr, 10);
    struct DownloadEnd {
        ~DownloadEnd() { Screen::download_end(); }
    } end_download;
    Screen::download_start(1, expected);
    Screen::download(part, expected);
    bool got = f.download(where, part, log);
    Screen::download("", 0);
    if (!got || !good(part)) {
        unlink(part.c_str());
        // What the list names and the server does not have: the list is too old, whatever its time says.
        std::string host = where.substr(0, where.size() - item->data.at("PATH").size() - 1);
        const timespec never[2] = {{0, 0}, {0, 0}};
        utimensat(AT_FDCWD, (ctx_.cfg.host("/var/cache/edb/binhost/") + host.substr(host.find("://") + 3) + "/Packages").c_str(), never, 0);
        fail("cannot get " + where + "; the next run asks for a new list of packages");
    }
    struct stat st;
    if (stat(part.c_str(), &st)) fail_errno(part);
    Screen::download_done(uint64_t(st.st_size));
    if (strict) check(part, part + ".look"); // before it is kept: among our own packages nobody could tell any more where it came from
    st.st_uid = geteuid(), st.st_gid = getegid(), st.st_mode = S_IFREG | 0644;
    clone_file(part, to + ".partial", st);
    unlink(part.c_str());
    if (rename((to + ".partial").c_str(), to.c_str())) fail_errno("cannot keep " + to);
    return to;
}

bool BinStore::holds(const std::string& cpv, const std::string& build_time) const {
    auto it = items_.find(cpv);
    return it != items_.end() && std::any_of(it->second.begin(), it->second.end(), [&](auto& i) { auto t = i.data.find("BUILD_TIME"); return t != i.data.end() && t->second == build_time; });
}
std::string BinStore::quickpkg(Pkg& p, bool with_config, const std::string& root, bool with_unmodified) {
    Job j(ctx_, p, Job::InstalledPkg);
    j.prepare_dirs();
    for (auto& n : list_all(p.dir))
        if (n != "CONTENTS" && n != "COUNTER") {
            struct stat st;
            if (!stat((p.dir + n).c_str(), &st) && S_ISREG(st.st_mode)) clone_file(p.dir + n, j.info + "/" + n, st);
        }
    Protect protect(root, ctx_.cfg.get("CONFIG_PROTECT"), ctx_.cfg.get("CONFIG_PROTECT_MASK"));
    std::map<std::pair<dev_t, ino_t>, std::string> seen;
    std::vector<std::string> left;
    for (auto& [path, e] : read_contents(p.dir + "CONTENTS")) {
        std::string from = root + path, to = j.image + path;
        struct stat st;
        if (lstat(from.c_str(), &st)) continue;
        // A directory of the package that is a link here (/bin -> usr/bin) is packed as the directory it was.
        if (struct stat t; e.type == Entry::Dir && S_ISLNK(st.st_mode) && !stat(from.c_str(), &t) && S_ISDIR(t.st_mode)) st = t;
        if (S_ISDIR(st.st_mode)) {
            make_dirs(to);
            if (lchown(to.c_str(), st.st_uid, st.st_gid)) {}
            chmod(to.c_str(), st.st_mode & 07777);
            continue;
        }
        make_dirs(dir_name(to));
        if (S_ISLNK(st.st_mode)) {
            if (symlink(link_target(from).c_str(), to.c_str())) fail_errno("cannot copy " + from);
            struct timespec t[2] = {st.st_atim, st.st_mtim};
            utimensat(AT_FDCWD, to.c_str(), t, AT_SYMLINK_NOFOLLOW);
        } else if (S_ISREG(st.st_mode)) {
            if (!with_config && protect.covers(from) && !(with_unmodified && md5_file(from) == e.md5)) { // may hold secrets
                left.push_back(path);
                continue;
            }
            auto [it, fresh] = seen.try_emplace({st.st_dev, st.st_ino}, to);
            if (fresh) clone_file(from, to, st);
            else if (link(it->second.c_str(), to.c_str())) fail_errno("cannot link " + to);
        }
    }
    for (auto& f : left) j.say(" * left out, because it is configuration: " + f);
    std::string out = create(j);
    j.clean();
    return out;
}
} // namespace rp
