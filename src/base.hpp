#pragma once
#include "resolver.hpp"

#include <unordered_set>

namespace rp {
// The system proper and everything else. /etc/alembique/base.conf turns it on: "repos NAME..." says where the base may come
// from (without it: the main repository), every other line is a package that belongs to it besides those of the profile.
struct Base {
    using Versions = std::function<std::vector<Pkg*>(sv cp)>; // what is, or will be, installed

    bool on = false;
    std::vector<std::string> repos;
    std::vector<Atom> atoms; // the profile's and the listed ones

    static Base read(const Config& c);
    bool may_come_from(const Config& c, const Pkg& p) const;
    // Everything the base needs to run. Where one of several would do, one from the allowed repositories.
    std::unordered_set<Pkg*> members(const Config& c, const Versions& v) const;
    // Lets a plan take packages of the base only from where it may come from, and none at all unless it is `open`.
    void bind(const Config& c, const Installed& i, Options& o, bool open) const;
    // What is wrong with a plan. `open`: the base itself may change.
    std::vector<std::string> objections(const Config& c, const Installed& i, const std::vector<Merge>& plan, bool open) const;
};
Base::Versions as_installed(const Installed& i);
Base::Versions as_planned(const Installed& i, const std::vector<Merge>& plan);
} // namespace rp
