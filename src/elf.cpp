#include "elf.hpp"

#include <bit>
#include <cstring>
#include <elf.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

namespace rp {
namespace {
struct Map {
    const uint8_t* p = nullptr;
    size_t n = 0;
    ~Map() {
        if (p) munmap(const_cast<uint8_t*>(p), n);
    }
};
template <class Eh, class Ph, class Sh, class Dyn> void parse(const Map& m, bool swap, Elf& e) {
    auto v = [&](auto x) { return swap ? std::byteswap(x) : x; };
    auto at = [&](uint64_t off, uint64_t len) { return off <= m.n && len <= m.n - off; };
    auto text = [&](uint64_t off) -> std::string {
        if (off >= m.n) return {};
        auto* s = reinterpret_cast<const char*>(m.p + off);
        return std::string(s, strnlen(s, m.n - off));
    };
    Eh h;
    std::memcpy(&h, m.p, sizeof h);
    e.type = v(h.e_type), e.machine = v(h.e_machine), e.flags = v(h.e_flags);
    std::vector<Ph> ph;
    for (unsigned i = 0; i < v(h.e_phnum); ++i) {
        uint64_t o = v(h.e_phoff) + uint64_t(i) * v(h.e_phentsize);
        if (v(h.e_phentsize) < sizeof(Ph) || !at(o, sizeof(Ph))) break;
        ph.emplace_back();
        std::memcpy(&ph.back(), m.p + o, sizeof(Ph));
    }
    auto offset = [&](uint64_t addr) -> uint64_t {
        for (auto& p : ph)
            if (v(p.p_type) == PT_LOAD && addr >= v(p.p_vaddr) && addr - v(p.p_vaddr) < v(p.p_filesz))
                return addr - v(p.p_vaddr) + v(p.p_offset);
        return m.n;
    };
    for (auto& p : ph) {
        uint32_t t = v(p.p_type), f = v(p.p_flags);
        if (t == PT_INTERP) e.interp = true;
        if (t == PT_GNU_STACK && (f & PF_X)) e.execstack = true;
        if (t == PT_LOAD && (f & PF_W) && (f & PF_X)) e.wx = true;
        if (t != PT_DYNAMIC) continue;
        std::vector<Dyn> dyn;
        uint64_t strings = 0;
        for (uint64_t o = v(p.p_offset), end = o + v(p.p_filesz); o + sizeof(Dyn) <= end && at(o, sizeof(Dyn)); o += sizeof(Dyn)) {
            Dyn d;
            std::memcpy(&d, m.p + o, sizeof d);
            if (v(d.d_tag) == DT_NULL) break;
            if (v(d.d_tag) == DT_STRTAB) strings = offset(v(d.d_un.d_ptr));
            dyn.push_back(d);
        }
        e.dynamic = !dyn.empty();
        std::string run;
        for (auto& d : dyn) {
            uint64_t x = v(d.d_un.d_val);
            switch (v(d.d_tag)) {
            case DT_NEEDED: e.needed.push_back(text(strings + x)); break;
            case DT_SONAME: e.soname = text(strings + x); break;
            case DT_RPATH: e.rpath = text(strings + x); break;
            case DT_RUNPATH: run = text(strings + x); break;
            case DT_TEXTREL: e.textrel = true; break;
            case DT_FLAGS_1: e.pie = x & DF_1_PIE; break;
            case DT_FLAGS: e.textrel = e.textrel || (x & DF_TEXTREL); break;
            }
        }
        if (!run.empty()) e.rpath = run;
    }
    uint64_t names = 0;
    auto section = [&](unsigned i, Sh& s) {
        uint64_t o = v(h.e_shoff) + uint64_t(i) * v(h.e_shentsize);
        if (!v(h.e_shoff) || v(h.e_shentsize) < sizeof(Sh) || !at(o, sizeof(Sh))) return false;
        std::memcpy(&s, m.p + o, sizeof s);
        return true;
    };
    Sh s;
    if (section(v(h.e_shstrndx), s)) names = v(s.sh_offset);
    for (unsigned i = 0; i < v(h.e_shnum) && section(i, s); ++i) {
        if (v(s.sh_type) == SHT_SYMTAB) e.symtab = true;
        if (names && text(names + v(s.sh_name)).starts_with(".debug_")) e.debug = true;
    }
}
} // namespace

std::optional<Elf> read_elf(const std::string& path) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return {};
    struct stat st;
    Map m;
    unsigned char magic[EI_NIDENT];
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= off_t(sizeof(Elf32_Ehdr)) &&
        pread(fd, magic, sizeof magic, 0) == ssize_t(sizeof magic) && !std::memcmp(magic, ELFMAG, SELFMAG)) {
        void* p = mmap(nullptr, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p != MAP_FAILED) m.p = static_cast<uint8_t*>(p), m.n = st.st_size;
    }
    close(fd);
    if (!m.p) return {};
    Elf e;
    e.wide = magic[EI_CLASS] == ELFCLASS64;
    bool swap = (magic[EI_DATA] == ELFDATA2MSB) != (std::endian::native == std::endian::big);
    if (e.wide && m.n < sizeof(Elf64_Ehdr)) return {};
    if (e.wide) parse<Elf64_Ehdr, Elf64_Phdr, Elf64_Shdr, Elf64_Dyn>(m, swap, e);
    else parse<Elf32_Ehdr, Elf32_Phdr, Elf32_Shdr, Elf32_Dyn>(m, swap, e);
    return e;
}

std::string Elf::arch() const {
    switch (machine) {
    case EM_X86_64: return "X86_64";
    case EM_386: return "386";
    case EM_AARCH64: return "AARCH64";
    case EM_ARM: return "ARM";
    case EM_PPC: return "PPC";
    case EM_PPC64: return "PPC64";
    case EM_RISCV: return "RISCV";
    case EM_LOONGARCH: return "LOONGARCH";
    case EM_MIPS: return "MIPS";
    case EM_S390: return "S390";
    case EM_SPARC: return "SPARC";
    case EM_SPARC32PLUS: return "SPARC32PLUS";
    case EM_SPARCV9: return "SPARCV9";
    case EM_PARISC: return "PARISC";
    case EM_68K: return "68K";
    case EM_ALPHA: return "ALPHA";
    case EM_BPF: return "BPF";
    default: return "UNKNOWN_TYPE";
    }
}
std::string Elf::category() const {
    std::string bits = wide ? "64" : "32";
    switch (machine) {
    case EM_X86_64: return wide ? "x86_64" : "x86_x32";
    case EM_386: return "x86_32";
    case EM_AARCH64:
    case EM_ARM: return "arm_" + bits;
    case EM_PPC:
    case EM_PPC64: return "ppc_" + bits;
    case EM_S390: return "s390_" + bits;
    case EM_SPARC:
    case EM_SPARC32PLUS:
    case EM_SPARCV9: return "sparc_" + bits;
    case EM_PARISC: return "hppa_" + bits;
    case EM_68K: return "m68k_" + bits;
    case EM_ALPHA: return "alpha_" + bits;
    case EM_RISCV: {
        std::string s = wide ? "lp64" : "ilp32";
        if (flags == EF_RISCV_RVC) return "riscv_" + s;
        if (flags == (EF_RISCV_RVC | EF_RISCV_FLOAT_ABI_DOUBLE)) return "riscv_" + s + "d";
        return {};
    }
    case EM_LOONGARCH: {
        static const char* const names[] = {"", "lp64s", "lp64f", "lp64d", "", "ilp32s", "ilp32f", "ilp32d"};
        sv n = names[flags & 7];
        return n.empty() ? std::string() : "loong_" + std::string(n);
    }
    case EM_MIPS:
        switch (flags & 0xf000) {
        case 0x1000: return "mips_o32";
        case 0x2000: return "mips_o64";
        case 0x3000: return "mips_eabi32";
        case 0x4000: return "mips_eabi64";
        }
        return flags & EF_MIPS_ABI2 ? "mips_n32" : wide ? "mips_n64" : std::string();
    default: return {};
    }
}
} // namespace rp
