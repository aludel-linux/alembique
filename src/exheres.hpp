#pragma once
#include "util.hpp"

#include <map>
#include <vector>

// Recipes of Exherbo (exheres-0). Their metadata is translated into the form Gentoo's has, so that the resolver,
// the records of installed packages and binary packages need to know one form only.
namespace rp::exheres {
// One item of DEPENDENCIES, MYOPTIONS, LICENCES or DOWNLOADS.
struct Item {
    enum Kind : uint8_t { Word, Label, Group, Any, If };
    Kind kind = Word;
    std::string text;        // the word, the label without its colon, or the option of a condition
    std::vector<Item> kids;
    std::map<std::string, std::vector<std::string>> notes; // [[ key = value ]]
    const std::string& note(const std::string& k) const;
};
// Throws std::runtime_error when brackets do not match.
std::vector<Item> parse(sv text);

// "scm" -> "9999", "1.2-scm" -> "1.2.9999", "1.0-beta2" -> "1.0_beta2"
std::string version(sv v);

// What is different on this system.
struct Target {
    std::string chost, arch;
    bool gentoo = true; // packages of Gentoo are there too: use its names, and its defaults for flags they share
    StrMap<std::string> names;    // cat/pkg of Exherbo -> cat/pkg[:slot] of Gentoo; "-": nothing is needed
    StrMap<std::string> licences;
    struct Default {
        std::string cp; // or */*
        std::vector<std::string> options; // "ssl", "-ssl", "providers:openssl", "providers:-*"
    };
    std::vector<Default> defaults; // options.conf of the profile
    std::string tag;               // changes whenever the translation may come out differently
    std::string name(sv cp) const; // for the package itself: never "-", without a slot
};
// The table that comes with the program, and lines like it from the user.
void add_names(Target& t, sv table);
void add_options(Target& t, sv options_conf);
const char* name_table(); // data/exherbo-names

struct Origin { // where a recipe comes from: packages/CATEGORY/PN/PN-VERSION.exheres-0
    std::string category, pn, ver;
};
std::optional<Origin> origin(sv path);

// The flag an option becomes. `single`: exactly one of its group can be chosen.
std::string flag(sv option, bool single = false);

// The metadata as a cache entry holds it, from what sh/exheres.bash found out. Trouble it could work around goes to `notes`.
std::string translate(const std::map<std::string, std::string>& raw, const Origin& o, const Target& t, std::vector<std::string>* notes = nullptr);

// A dependency like dev-libs/foo:2[>=1.2&<3][ssl]: any of these lists of atoms will do. Empty: nothing is needed.
std::vector<std::vector<std::string>> atoms(sv spec, const Target& t);
// What metadata/repository_mask.conf names, as atoms.
std::vector<std::string> masks(sv text, const Target& t);
} // namespace rp::exheres
