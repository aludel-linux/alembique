#pragma once
#include "util.hpp"

namespace rp {
struct Elf {
    uint16_t type = 0, machine = 0;
    bool wide = false; // 64-bit
    uint32_t flags = 0;
    bool dynamic = false, symtab = false, debug = false;
    bool textrel = false, execstack = false, wx = false;
    bool interp = false, pie = false; // pie: a program, although its type says shared object
    std::string soname, rpath;
    std::vector<std::string> needed;
    std::string arch() const;     // as in NEEDED.ELF.2: X86_64, 386, AARCH64
    std::string category() const; // multilib category: x86_64, x86_32, arm_64
};
std::optional<Elf> read_elf(const std::string& path);
} // namespace rp
