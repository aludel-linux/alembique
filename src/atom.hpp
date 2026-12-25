#pragma once
#include "util.hpp"

namespace rp {
struct UseDep {
    enum Kind : uint8_t {
        On,       // [f]
        Off,      // [-f]
        IfOn,     // [f?]   on if the parent has it
        IfOff,    // [!f?]  off if the parent lacks it
        Same,     // [f=]
        Opposite, // [!f=]
    };
    std::string flag;
    Kind kind = On;
    char dflt = 0; // '+' or '-', from (+) and (-)
};

struct Atom {
    enum Op : uint8_t { Any, Eq, EqGlob, Tilde, Lt, Le, Gt, Ge };
    std::string cp;
    std::string version;
    std::string slot, subslot, repo;
    std::vector<UseDep> use;
    Op op = Any;
    uint8_t blocker = 0; // 1: !atom, 2: !!atom
    char slot_op = 0;    // '=' or '*'
    bool wildcard = false; // cp has a '*', only allowed in configuration

    std::string str() const;
    bool matches_version(sv v) const;
    bool matches_cp(sv other) const;
    bool matches_slot(sv s, sv sub) const;
};

// `config` allows the extended syntax of /etc/portage: */*, cat/*, */pkg.
std::optional<Atom> parse_atom(sv s, bool config = false);
bool glob_match(sv pattern, sv s);
} // namespace rp
