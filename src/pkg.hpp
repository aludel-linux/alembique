#pragma once
#include "dep.hpp"

#include <array>

namespace rp {
enum DepClass : uint8_t { DEPEND, BDEPEND, RDEPEND, IDEPEND, PDEPEND, DEP_CLASSES };

// Why an ebuild is not visible.
enum Mask : uint8_t { MaskEapi = 1, MaskPackage = 2, MaskUnstable = 4, MaskMissing = 8, MaskLicense = 16 };

struct Flag {
    sv name;
    bool dflt = false;
    bool on = false;
    bool fixed = false; // forced or masked by the profile
};

struct Pkg {
    sv cp;           // interned, so equal names share one pointer
    std::string ver;
    sv slot, subslot;
    int repo = -1;   // index into Config::repos, -1 when unknown
    bool installed = false;
    std::string data; // the buffer every sv below points into
    sv eapi, keywords, iuse, license, required_use, use;
    std::array<sv, DEP_CLASSES> dep_text, recorded; // recorded: installed, as written when it was built

    std::vector<Flag> flags; // sorted by name
    bool flags_ready = false;
    int8_t visible = -1;
    std::string mask_reason;
    uint8_t mask = 0; // Mask bits, valid once visible is known
    std::array<Dep, DEP_CLASSES> deps;
    uint8_t deps_ready = 0;
    std::array<std::string, DEP_CLASSES> live; // installed: dependencies taken from today's ebuild
    bool live_ready = false;

    std::string recipe;    // the file it is built from, when that is not where an ebuild would be
    std::string dir;       // installed: its directory in /var/db/pkg
    std::string binary;    // the binary package that can stand in for a build
    std::array<const Dep*, DEP_CLASSES> packed{}; // what that binary needs, which is not always what the ebuild says
    std::vector<std::string> refused; // binary packages that turned out not to fit into this plan
    bool binary_known = false;
    bool prebuilt = false; // known from the binary package alone, whatever the ebuild says today

    const Flag* flag(sv name) const;
    // Any line of the metadata, for the fields the resolver does not need.
    sv meta(sv key) const;
    sv pn() const { return cp.substr(cp.find('/') + 1); }
    sv category() const { return cp.substr(0, cp.find('/')); }
    std::string pf() const { return std::string(pn()) + "-" + ver; }
    std::string cpv() const { return std::string(cp) + "-" + ver; }
    std::string slot_key() const { return std::string(cp) + ":" + std::string(slot); }
};
} // namespace rp
