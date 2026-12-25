// Do libraries still have what the programs around them use? A new version may drop functions without a new soname,
// and a program built elsewhere may want newer ones than there are.
#include "extras.hpp"

#include <algorithm>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace rp {
namespace {
template <class Eh, class Sh, class Sym, class Dyn> std::optional<Symbols> parse(const uint8_t* p, size_t n) {
    auto fits = [&](uint64_t off, uint64_t len) { return off <= n && len <= n - off; };
    auto get = [&]<class T>(uint64_t off, T& to) {
        if (!fits(off, sizeof(T))) return false;
        std::memcpy(&to, p + off, sizeof(T));
        return true;
    };
    Eh h;
    if (!get(0, h) || !h.e_shoff || h.e_shentsize < sizeof(Sh)) return {};
    std::vector<Sh> sh(h.e_shnum);
    for (size_t i = 0; i < sh.size(); ++i)
        if (!get(h.e_shoff + i * h.e_shentsize, sh[i])) return {};
    auto text = [&](const Sh& tab, uint64_t at) -> std::string {
        uint64_t o = tab.sh_offset + at;
        if (at >= tab.sh_size || !fits(o, 1)) return {};
        auto* s = reinterpret_cast<const char*>(p + o);
        return std::string(s, strnlen(s, std::min<uint64_t>(n - o, tab.sh_size - at)));
    };
    Symbols r;
    const Sh *syms = nullptr, *vers = nullptr;
    std::map<unsigned, std::string> offered;                              // index -> version of ours
    std::map<unsigned, std::pair<std::string, std::string>> asked;        // index -> version, library
    for (auto& s : sh) {
        if (s.sh_type == SHT_DYNSYM) syms = &s;
        if (s.sh_type == SHT_GNU_versym) vers = &s;
        if (s.sh_link >= sh.size()) continue;
        auto& str = sh[s.sh_link];
        if (s.sh_type == SHT_DYNAMIC)
            for (uint64_t o = s.sh_offset; o + sizeof(Dyn) <= s.sh_offset + s.sh_size; o += sizeof(Dyn)) {
                Dyn d;
                if (!get(o, d) || d.d_tag == DT_NULL) break;
                if (d.d_tag == DT_NEEDED) r.needed.push_back(text(str, d.d_un.d_val));
                if (d.d_tag == DT_SONAME) r.soname = text(str, d.d_un.d_val);
            }
        if (s.sh_type == SHT_GNU_verdef) {
            uint64_t o = s.sh_offset;
            for (unsigned i = 0; i < s.sh_info; ++i) {
                Elf64_Verdef d; // the same layout for both classes
                Elf64_Verdaux a;
                if (!get(o, d) || !get(o + d.vd_aux, a)) break;
                std::string v = text(str, a.vda_name);
                offered[d.vd_ndx & 0x7fff] = v;
                if (!(d.vd_flags & VER_FLG_BASE)) r.versions.insert(v);
                if (!d.vd_next) break;
                o += d.vd_next;
            }
        }
        if (s.sh_type == SHT_GNU_verneed) {
            uint64_t o = s.sh_offset;
            for (unsigned i = 0; i < s.sh_info; ++i) {
                Elf64_Verneed d;
                if (!get(o, d)) break;
                std::string lib = text(str, d.vn_file);
                uint64_t x = o + d.vn_aux;
                for (unsigned k = 0; k < d.vn_cnt; ++k) {
                    Elf64_Vernaux a;
                    if (!get(x, a)) break;
                    asked[a.vna_other & 0x7fff] = {text(str, a.vna_name), lib};
                    if (!a.vna_next) break;
                    x += a.vna_next;
                }
                if (!d.vn_next) break;
                o += d.vn_next;
            }
        }
    }
    if (!syms || syms->sh_link >= sh.size() || syms->sh_entsize < sizeof(Sym)) return r;
    for (uint64_t i = 1, c = syms->sh_size / syms->sh_entsize; i < c; ++i) {
        Sym s;
        if (!get(syms->sh_offset + i * syms->sh_entsize, s)) break;
        unsigned bind = s.st_info >> 4, type = s.st_info & 15, see = s.st_other & 3;
        if ((bind != STB_GLOBAL && bind != STB_WEAK && bind != STB_GNU_UNIQUE) || type == STT_SECTION || type == STT_FILE) continue;
        std::string name = text(sh[syms->sh_link], s.st_name);
        if (name.empty()) continue;
        uint16_t v = 1;
        if (vers) get(vers->sh_offset + i * 2, v);
        if (s.st_shndx == SHN_UNDEF) {
            if (bind == STB_WEAK) continue; // allowed to be missing
            auto a = asked.find(v & 0x7fff);
            if ((v & 0x7fff) > 1 && a != asked.end()) r.wanted[name + "@" + a->second.first] = a->second.second;
            else r.wanted.emplace(name, "");
        } else if (see == STV_DEFAULT || see == STV_PROTECTED) {
            auto o = offered.find(v & 0x7fff);
            if ((v & 0x7fff) > 1 && o != offered.end()) r.defined.insert(name + "@" + o->second);
            if (!(v & 0x8000)) r.defined.insert(name);
        }
    }
    return r;
}
struct Needed { // a line of NEEDED.ELF.2
    std::string path, soname, category;
    std::vector<std::string> needed;
};
std::vector<Needed> needed_of(const std::string& file) {
    std::vector<Needed> r;
    if (auto t = read_file(file)) each_line(*t, [&](sv l) {
        std::vector<std::string> f;
        for (size_t i = 0; i <= l.size();) {
            size_t e = std::min(l.find(';', i), l.size());
            f.emplace_back(l.substr(i, e - i));
            i = e + 1;
        }
        if (f.size() < 5) return;
        Needed x{f[1], f[2], f.size() > 5 ? std::string(trim(f[5])) : "", {}};
        for (size_t i = 0; i <= f[4].size() && !f[4].empty();) {
            size_t e = std::min(f[4].find(',', i), f[4].size());
            x.needed.push_back(f[4].substr(i, e - i));
            i = e + 1;
        }
        r.push_back(std::move(x));
    });
    return r;
}
// Some programs carry the soname of the library they were built with; the library is the one that is called so.
bool real(const std::string& path, const std::string& soname) { return base_name(path) == soname || path.find("/lib") != std::string::npos; }
std::string bare(const std::string& s) { return s.substr(0, s.find('@')); }
} // namespace

std::optional<Symbols> read_symbols(const std::string& path) {
    auto e = read_elf(path);
    if (!e || !e->dynamic) return {};
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return {};
    struct stat st;
    void* p = MAP_FAILED;
    if (!fstat(fd, &st) && st.st_size > off_t(sizeof(Elf64_Ehdr))) p = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return {};
    auto* b = static_cast<const uint8_t*>(p);
    std::optional<Symbols> r;
    if (b[EI_DATA] == ELFDATA2LSB) // the systems this runs on; others are left alone
        r = b[EI_CLASS] == ELFCLASS64 ? parse<Elf64_Ehdr, Elf64_Shdr, Elf64_Sym, Elf64_Dyn>(b, st.st_size) : parse<Elf32_Ehdr, Elf32_Shdr, Elf32_Sym, Elf32_Dyn>(b, st.st_size);
    munmap(p, st.st_size);
    if (r) r->category = e->category();
    return r;
}

std::vector<Breakage> check_abi(const Config& c, const Installed& inst, const std::string& image, const Pkg* old) {
    std::vector<Breakage> out;
    using Key = std::pair<std::string, std::string>; // soname, category
    struct File {
        std::string path;
        Symbols s;
        bool program;
    };
    std::vector<File> mine;
    std::map<Key, size_t> fresh;
    walk_tree(image, [&](const std::string& p, const struct stat& st) {
        if (!S_ISREG(st.st_mode) || st.st_size < 64 || p.starts_with("/usr/lib/debug/")) return;
        auto s = read_symbols(image + p);
        if (!s) return;
        auto e = read_elf(image + p);
        mine.push_back({p, std::move(*s), e && e->interp});
    });
    if (mine.empty() && !old) return out;
    for (size_t i = 0; i < mine.size(); ++i) {
        auto& s = mine[i].s;
        auto [it, first] = fresh.try_emplace({s.soname.empty() ? base_name(mine[i].path) : s.soname, s.category}, i);
        if (!first && !real(mine[it->second].path, s.soname) && real(mine[i].path, s.soname)) it->second = i;
    }
    struct Seen {
        const Pkg* p;
        std::vector<Needed> v;
    };
    std::vector<Seen> all;
    std::map<Key, std::string> libs; // what the system has without the old version
    std::vector<Needed> gone;
    for (Pkg* p : inst.all) {
        auto v = needed_of(p->dir + "/NEEDED.ELF.2");
        if (p == old) {
            gone = std::move(v);
            continue;
        }
        for (auto& n : v) {
            bool plain = n.path.starts_with("/lib") || n.path.starts_with("/usr/lib");
            std::string name = n.soname.empty() ? base_name(n.path) : n.soname;
            auto [it, first] = libs.try_emplace({name, n.category}, n.path);
            // One in the common directory wins over a private copy.
            if (!first && real(n.path, name) && !real(it->second, name)) it->second = n.path;
            else if (!first && plain && std::count(n.path.begin(), n.path.end(), '/') < std::count(it->second.begin(), it->second.end(), '/')) it->second = n.path;
        }
        if (!v.empty()) all.push_back({p, std::move(v)});
    }
    std::map<std::string, std::optional<Symbols>> cache;
    auto load = [&](const Key& k) -> const Symbols* { // as it is going to be
        if (auto f = fresh.find(k); f != fresh.end()) return &mine[f->second].s;
        auto l = libs.find(k);
        if (l == libs.end()) return nullptr;
        auto [it, first] = cache.try_emplace(l->second);
        if (first) it->second = read_symbols(c.root + l->second);
        return it->second ? &*it->second : nullptr;
    };
    // Every library a file gets at run time. False when one of them cannot be found.
    auto closure = [&](const Symbols& s, std::vector<const Symbols*>& to) {
        std::set<std::string> done;
        std::vector<std::string> todo = s.needed;
        bool whole = true;
        while (!todo.empty()) {
            std::string n = todo.back();
            todo.pop_back();
            if (!done.insert(n).second) continue;
            auto* l = load({n, s.category});
            if (!l) {
                whole = whole && n.starts_with("ld-");
                continue;
            }
            to.push_back(l);
            todo.insert(todo.end(), l->needed.begin(), l->needed.end());
        }
        return whole;
    };

    // Libraries that lost something, and who used it.
    for (auto& n : gone) {
        if (n.soname.empty() || !real(n.path, n.soname)) continue;
        auto f = fresh.find({n.soname, n.category});
        if (f == fresh.end()) continue; // a library that is gone altogether is kept or reported when merging
        auto was = read_symbols(c.root + n.path);
        if (!was) continue;
        auto& is = mine[f->second].s;
        std::set<std::string> lost;
        for (auto& s : was->defined)
            if (!is.defined.contains(s) && !(s.find('@') != std::string::npos && is.versions.empty() && is.defined.contains(bare(s)))) lost.insert(s);
        if (lost.empty()) continue;
        for (auto& [p, v] : all)
            for (auto& u : v) {
                if (u.category != n.category || std::find(u.needed.begin(), u.needed.end(), n.soname) == u.needed.end()) continue;
                auto s = read_symbols(c.root + u.path);
                if (!s) continue;
                Breakage b{p->cpv(), u.path, n.soname, {}};
                std::vector<const Symbols*> rest;
                bool looked = false;
                for (auto& [w, lib] : s->wanted) {
                    if (!lost.contains(w) || (!lib.empty() && lib != n.soname)) continue;
                    // It may come from somewhere else; a version only counts while this library still knows its name.
                    if (lib.empty() || is.versions.contains(w.substr(w.find('@') + 1))) {
                        if (!looked) closure(*s, rest), looked = true;
                        if (std::any_of(rest.begin(), rest.end(), [&](auto* x) { return x->defined.contains(w); })) continue;
                    }
                    b.symbols.push_back(w);
                }
                if (!b.symbols.empty()) out.push_back(std::move(b));
            }
    }
    // What the new files ask of the system.
    for (auto& f : mine) {
        std::map<std::string, std::vector<std::string>> missing;
        std::vector<const Symbols*> v;
        for (auto& n : f.s.needed)
            if (!load({n, f.s.category}) && !libs.contains({n, f.s.category}) && !n.starts_with("ld-")) {
                bool there = false; // not every library belongs to a package
                for (const char* d : {"/lib64/", "/usr/lib64/", "/lib/", "/usr/lib/", "/usr/local/lib64/", "/usr/local/lib/"}) there = there || exists(c.root + d + n);
                for (auto& x : list_dir(image + dir_name(f.path))) there = there || x == n;
                if (!there) missing[n];
            }
        for (auto& [w, lib] : f.s.wanted) {
            if (lib.empty()) continue;
            auto* l = load({lib, f.s.category});
            if (!l || l->defined.contains(w) || (l->versions.empty() && l->defined.contains(bare(w)))) continue;
            if (l->versions.contains(w.substr(w.find('@') + 1))) { // libpthread.so.0 of today: the names are all in libc.so.6
                if (v.empty()) closure(f.s, v);
                if (std::any_of(v.begin(), v.end(), [&](auto* x) { return x->defined.contains(w); })) continue;
            }
            missing[lib].push_back(w);
        }
        if (f.program) {
            v.clear();
            if (closure(f.s, v))
                for (auto& [w, lib] : f.s.wanted)
                    if (lib.empty() && !f.s.defined.contains(w) && std::none_of(v.begin(), v.end(), [&](auto* x) { return x->defined.contains(w); })) missing[""].push_back(w);
        }
        for (auto& [lib, v] : missing) out.push_back({"", f.path, lib, v});
    }
    return out;
}

std::string describe(const std::vector<Breakage>& v) {
    std::string r;
    size_t n = 0;
    for (auto& b : v) {
        if (++n > 20) {
            r += " *   ... and " + std::to_string(v.size() - 20) + " more files\n";
            break;
        }
        r += " *   " + (b.package.empty() ? "" : b.package + ": ") + b.file;
        if (b.symbols.empty()) r += " needs " + b.library + ", which is not there\n";
        else {
            r += (b.library.empty() ? " uses what no library has: " : b.package.empty() ? " wants from " + b.library + ": " : " uses from " + b.library + ": ");
            for (size_t i = 0; i < b.symbols.size() && i < 4; ++i) r += (i ? ", " : "") + b.symbols[i];
            if (b.symbols.size() > 4) r += " and " + std::to_string(b.symbols.size() - 4) + " more";
            r += "\n";
        }
    }
    return r;
}
} // namespace rp
