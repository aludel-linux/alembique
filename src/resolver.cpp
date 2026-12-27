#include "resolver.hpp"

#include "version.hpp"

#include <algorithm>
#include <functional>
#include <set>

namespace rp {
namespace {

std::string key_of(const Pkg& p) { return p.slot_key(); }
} // namespace

std::optional<bool> wanted(const Config& c, const UseDep& u, const Pkg* parent) {
    if (u.kind == UseDep::On) return true;
    if (u.kind == UseDep::Off) return false;
    bool on = parent && flag_on(c, *parent, u.flag);
    switch (u.kind) {
    case UseDep::IfOn: return on ? std::optional(true) : std::nullopt;
    case UseDep::IfOff: return on ? std::nullopt : std::optional(false);
    case UseDep::Same: return on;
    default: return !on;
    }
}

bool flag_on(const Config& c, const Pkg& p, sv flag) {
    if (auto* f = p.flag(flag)) return f->on;
    if (p.installed || p.prebuilt) {
        bool on = false;
        each_word(p.use, [&](sv w) { on = on || w == flag; });
        return on;
    }
    return c.implicit_flag(flag).value_or(false);
}

bool matches(const Config& c, const Pkg& p, const Atom& a, const Pkg* parent, bool with_use, bool ignore_subslot) {
    if (p.cp != a.cp || !a.matches_version(p.ver)) return false;
    if (!a.slot.empty() && a.slot != p.slot) return false;
    if (!ignore_subslot && !a.subslot.empty() && a.subslot != p.subslot) return false;
    if (!a.repo.empty() && a.repo != c.repo_name(p)) return false;
    if (!with_use) return true;
    for (auto& u : a.use) {
        auto w = wanted(c, u, parent);
        if (!w) continue;
        bool have;
        if (auto* f = p.flag(u.flag)) have = f->on;
        else if (auto i = c.implicit_flag(u.flag)) have = *i;
        else if (u.dflt) have = u.dflt == '+';
        else return false;
        if (have != *w) return false;
    }
    return true;
}

// ---- choosing a package for an atom ----------------------------------------

// A := dependency recorded at build time names the subslot it was built against.
static bool built_slot_op(const Atom& a, const Pkg* parent) {
    return parent && parent->installed && a.slot_op == '=' && !a.subslot.empty();
}

// Such a dependency may move to another subslot only if the package that has it can be built again.
bool Resolver::may_rebuild(const Atom& a, Pkg* parent) {
    if (!built_slot_op(a, parent)) return false;
    auto [it, fresh] = can_rebuild_.try_emplace(parent, false);
    if (fresh)
        for (Pkg* p : tree_.versions(parent->cp)) it->second = it->second || (p->slot == parent->slot && cfg_.is_visible(*p));
    return it->second;
}

bool Resolver::excluded(const Pkg& p) const {
    for (auto& a : opt_.exclude)
        if ((a.wildcard ? a.matches_cp(p.cp) : a.cp == p.cp) && a.matches_version(p.ver) && a.matches_slot(p.slot, p.subslot)) return true;
    return false;
}
bool Resolver::has_binary(Pkg& p) {
    if (!opt_.usepkg || !opt_.find_binary) return false;
    if (!p.binary_known) {
        cfg_.compute_flags(p);
        p.binary_known = true;
        opt_.find_binary(p);
    }
    return !p.binary.empty();
}
bool Resolver::usable_ebuild(Pkg& p) {
    if (opt_.installed_only || masked_.contains(&p) || !cfg_.is_visible(p)) return false;
    if (!opt_.exclude.empty() && excluded(p)) return false;
    if (opt_.refuse && opt_.refuse(p)) return false;
    return !opt_.usepkgonly || has_binary(p);
}

Pkg* Resolver::best_ebuild(const Atom& a, Pkg* parent, bool with_use, bool with_learned) {
    for (Pkg* p : tree_.versions(a.cp)) {
        if (!matches(cfg_, *p, a, parent, false, may_rebuild(a, parent))) continue;
        if (!usable_ebuild(*p)) continue;
        if (with_use && !a.use.empty()) {
            cfg_.compute_flags(*p);
            if (!matches(cfg_, *p, a, parent, true, may_rebuild(a, parent))) continue;
        }
        if (with_learned)
            if (auto it = learned_.find(key_of(*p)); it != learned_.end()) {
                cfg_.compute_flags(*p);
                bool ok = true;
                for (auto& r : it->second)
                    ok = ok && (matches(cfg_, *p, *r.atom, r.parent, true) || masked_.contains(r.parent));
                if (!ok) continue;
            }
        return p;
    }
    return nullptr;
}

// Highest package in the slot that suits every request at once.
Pkg* Resolver::join(sv cp, sv slot, const std::vector<Req>& reqs) {
    auto fits = [&](Pkg* p) {
        for (auto& r : reqs)
            if (!matches(cfg_, *p, *r.atom, r.parent, true, may_rebuild(*r.atom, r.parent))) return false;
        return true;
    };
    for (Pkg* p : tree_.versions(cp)) {
        if (p->slot != slot || !usable_ebuild(*p)) continue;
        cfg_.compute_flags(*p);
        if (fits(p)) return p;
    }
    Pkg* i = inst_.in_slot(cp, slot);
    return i && !rebuild_.contains(key_of(*i)) && fits(i) ? i : nullptr;
}

bool Resolver::use_differs(Pkg& old, Pkg& now) const {
    if (!opt_.newuse && !opt_.changed_use) return false;
    cfg_.compute_flags(now);
    for (auto& f : now.flags) {
        auto* o = old.flag(f.name);
        if ((o && o->on) != f.on) return true;
        if (opt_.newuse && !o && !f.fixed) return true;
    }
    for (auto& o : old.flags) {
        if (now.flag(o.name)) continue;
        if (o.on || opt_.newuse) return true;
    }
    return false;
}

// Dependencies as they apply to one set of flags, without what := was bound to and without the C library.
std::string Resolver::plain_deps(const Pkg& flags, sv text) const {
    Dep d = parse_dep(text);
    StrSet on; // everything recorded, not only what was in IUSE then
    each_word(flags.use, [&](sv w) { on.emplace(w); });
    std::function<std::vector<std::string>(uint32_t, bool)> go = [&](uint32_t g, bool any) {
        std::vector<std::string> out;
        any = any || d.nodes[g].kind == DepNode::AnyOf;
        children(d, g, [&](uint32_t i) {
            auto& n = d.nodes[i];
            if (n.kind == DepNode::Leaf) {
                Atom a = d.atoms[n.atom];
                if (a.cp == "virtual/libc" || a.cp == "sys-libs/glibc" || a.cp == "sys-libs/musl") return;
                if (a.slot_op == '=') a.slot.clear(), a.subslot.clear();
                std::vector<UseDep> use;
                for (auto& u : a.use)
                    if (auto w = wanted(cfg_, u, &flags)) use.push_back({u.flag, *w ? UseDep::On : UseDep::Off, u.dflt});
                a.use = use;
                out.push_back(a.str());
                return;
            }
            if ((n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) && on.contains(n.text) != (n.kind == DepNode::IfUse)) return;
            auto in = go(i, any && n.kind != DepNode::All);
            if (in.empty()) return;
            std::string all;
            for (auto& x : in) all += x + " ";
            if (n.kind == DepNode::AnyOf && any) out.insert(out.end(), in.begin(), in.end()); // a choice in a choice
            else if (n.kind == DepNode::AnyOf) out.push_back(in.size() == 1 ? in[0] : "|| ( " + all + ")");
            else if (any && in.size() > 1 && !(d.nodes[i + 1].kind == DepNode::AnyOf && d.nodes[i + 1].end == n.end)) out.push_back("( " + all + ")");
            else out.insert(out.end(), in.begin(), in.end());
        });
        return out;
    };
    std::string r;
    if (!d.ok) return std::string(text);
    for (auto& x : go(0, false)) r += x + " ";
    return r;
}
bool Resolver::built_again(Pkg& old, Pkg& now) const {
    if (use_differs(old, now)) return true;
    if (opt_.newrepo && old.repo != now.repo) return true;
    if (opt_.changed_slot && (old.slot != now.slot || old.subslot != now.subslot)) return true;
    if (opt_.changed_deps)
        for (DepClass c : {DEPEND, BDEPEND, RDEPEND, IDEPEND, PDEPEND}) {
            if (!opt_.with_bdeps && (c == DEPEND || c == BDEPEND)) continue;
            if (old.recorded[c] != now.dep_text[c] && plain_deps(old, old.recorded[c]) != plain_deps(old, now.dep_text[c])) return true;
        }
    return false;
}

bool Resolver::keep_installed(const Pkg& inst, const Pkg& ebuild) const {
    int cmp = vercmp(inst.ver, ebuild.ver);
    return inst.slot != ebuild.slot ? (cmp > 0 || (cmp == 0 && (excluded(inst) || !opt_.changed_slot)))
                                    : (cmp > 0 && excluded(inst));
}

Pkg* Resolver::choose(const Req& r) {
    const Atom& a = *r.atom;
    bool slot_op = may_rebuild(a, r.parent);
    bool want_update = opt_.update && (!r.parent || opt_.deep);
    // Any reason to rebuild turns "again, because it was named" into "only where the reason holds".
    bool reasons = opt_.newuse || opt_.changed_use || opt_.newrepo || opt_.changed_deps || opt_.changed_slot;
    bool reinstall = !r.parent && !opt_.update && !opt_.noreplace && !reasons;
    auto usable = [&](Pkg* i) {
        if (rebuild_.contains(key_of(*i)) || !matches(cfg_, *i, a, r.parent, true, slot_op)) return false;
        if (auto it = learned_.find(key_of(*i)); it != learned_.end())
            for (auto& l : it->second)
                if (!masked_.contains(l.parent) && !matches(cfg_, *i, *l.atom, l.parent, true)) return false;
        return true;
    };
    if (!want_update && !reinstall && !opt_.emptytree) {
        Pkg* best = nullptr;
        if (auto it = sel_cp_.find(sv(a.cp)); it != sel_cp_.end())
            for (Sel* s : it->second)
                if (matches(cfg_, *s->pkg, a, r.parent, true, slot_op) &&
                    (!best || vercmp(s->pkg->ver, best->ver) > 0))
                    best = s->pkg;
        if (best) return best;
        for (Pkg* i : inst_.versions(a.cp)) {
            if (!usable(i)) continue;
            if (reasons)
                for (Pkg* c : tree_.versions(a.cp))
                    if (c->ver == i->ver && c->slot == i->slot && usable_ebuild(*c) && matches(cfg_, *c, a, r.parent, true, slot_op)) {
                        if (built_again(*i, *c)) return c;
                        break;
                    }
            return i;
        }
    }
    Pkg* c = best_ebuild(a, r.parent, true);
    Pkg* inst = nullptr;
    for (Pkg* i : inst_.versions(a.cp))
        if (usable(i)) {
            inst = i;
            break;
        }
    if (!c) return inst;
    // An older slot in the tree is no upgrade over a newer slot already installed, nor may --exclude downgrade.
    if (inst && keep_installed(*inst, *c)) return inst;
    if (reinstall || opt_.emptytree) return c;
    Pkg* i = inst_.in_slot(c->cp, c->slot);
    if (i && i->ver == c->ver && usable(i) && !built_again(*i, *c)) return i;
    return c;
}

// ---- one pass --------------------------------------------------------------
void Resolver::walk(Pkg* parent, const Dep& d, uint32_t node, DepClass c, bool optional) {
    children(d, node, [&](uint32_t i) {
        auto& n = d.nodes[i];
        switch (n.kind) {
        case DepNode::Leaf: need({&d.atoms[n.atom], parent, optional}, c); break;
        case DepNode::IfUse:
        case DepNode::IfNotUse:
            if (flag_on(cfg_, *parent, n.text) == (n.kind == DepNode::IfUse)) walk(parent, d, i, c, optional);
            break;
        case DepNode::All: walk(parent, d, i, c, optional); break;
        default: choices_.push_back({parent, &d, i, c, optional});
        }
    });
}

void Resolver::need(const Req& r, DepClass c) {
    if (r.atom->blocker) {
        if (!r.optional) blockers_.push_back(r);
    } else todo_.push_back({r, c});
}

// Like Portage's --dynamic-deps: an installed package follows the current ebuild of its version,
// so that fixes made without a new revision count. What := was built against stays as recorded.
const Dep& Resolver::deps(Pkg& p, DepClass c) {
    if (p.installed && opt_.dynamic_deps && !p.live_ready) {
        p.live_ready = true;
        Pkg* e = nullptr;
        for (Pkg* v : tree_.ebuilds(p.cp))
            if (!e && v->ver == p.ver && v->repo == p.repo) e = v;
        for (int k = 0; e && k < DEP_CLASSES; ++k) {
            std::string built;
            auto& d = deps_of(p, DepClass(k));
            std::function<void(uint32_t)> collect = [&](uint32_t g) {
                children(d, g, [&](uint32_t i) {
                    auto& n = d.nodes[i];
                    if (n.kind == DepNode::Leaf) {
                        auto& a = d.atoms[n.atom];
                        if (!a.blocker && built_slot_op(a, &p)) built += " " + a.str();
                    } else if ((n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) ||
                               flag_on(cfg_, p, n.text) == (n.kind == DepNode::IfUse)) {
                        collect(i);
                    }
                });
            };
            if (d.ok) collect(0);
            p.live[k] = std::string(e->dep_text[k]) + built;
        }
        if (e) {
            for (int k = 0; k < DEP_CLASSES; ++k) p.dep_text[k] = p.live[k];
            p.deps_ready = 0;
        }
    }
    return deps_of(p, c);
}

void Resolver::push_deps(Pkg* p) {
    if (p->installed && !opt_.deep) return;
    // Before anything is asked for: a binary has wishes of its own. With a ROOT elsewhere nothing below would look.
    if (!p->installed) has_binary(*p);
    for (DepClass c : {DEPEND, BDEPEND, RDEPEND, IDEPEND, PDEPEND}) {
        bool build = c == DEPEND || c == BDEPEND;
        if (!here(c)) continue;
        bool built = build && (p->installed || has_binary(*p)); // looked after with --with-bdeps=y, but not needed
        if (built && !opt_.with_bdeps) continue;
        auto& d = deps(*p, c);
        if (!d.ok) {
            res_.errors.push_back("cannot parse the dependencies of " + p->cpv());
            continue;
        }
        walk(p, d, 0, c, built);
    }
}

std::string Resolver::who(const Req& r) const {
    if (!r.parent) return "argument or set";
    return r.parent->cpv() + (r.parent->installed ? " (installed)" : "");
}

bool Resolver::has_alternative(Pkg* p) {
    if (!p || p->installed) return false;
    auto it = sel_.find(key_of(*p));
    if (it == sel_.end() || it->second.pkg != p) return false;
    masked_.insert(p);
    Pkg* alt = join(p->cp, p->slot, it->second.reqs);
    // Without a slot in the atom, another slot is just as good.
    bool other = !alt;
    for (auto& r : it->second.reqs) other = other && best_ebuild(*r.atom, r.parent, true, false);
    masked_.erase(p);
    return alt || (other && !it->second.reqs.empty());
}

// Another binary, or none, may stand in for this package from now on, and what the old one asked for counts no more.
void Resolver::look_again(Pkg* p) {
    p->binary_known = false;
    p->binary.clear();
    p->packed = {};
    renewed_.insert(p);
    for (auto& [key, l] : learned_) std::erase_if(l, [&](auto& r) { return r.parent == p; });
}

// A binary package wants what it was built against. When the plan has something else, another build of the same version may
// fit, and at the last the ebuild does: nothing has to be given up for that but time.
bool Resolver::drop_binary(const std::vector<Req>& reqs) {
    if (opt_.usepkgonly) return false;
    for (size_t i = reqs.size(); i-- > 0;) {
        Pkg* p = reqs[i].parent;
        if (renewed_.contains(p)) return true; // its old wishes may still come up until this pass is over
        if (!p || p->installed || p->prebuilt || p->binary.empty()) continue;
        bool own = std::any_of(p->packed.begin(), p->packed.end(), [&](const Dep* d) {
            return d && !d->atoms.empty() && std::greater_equal<>{}(reqs[i].atom, d->atoms.data()) && std::less<>{}(reqs[i].atom, d->atoms.data() + d->atoms.size());
        });
        if (!own) continue; // the ebuild asks for the same
        p->refused.push_back(p->binary);
        look_again(p);
        dirty_ = true;
        return true;
    }
    return false;
}

// Nothing is left for this request only because a binary package elsewhere wants what it was built against (an older
// openssl, say): that binary has to go, not the package that asks now.
bool Resolver::drop_rival(const Req& r) {
    const Atom& a = *r.atom;
    Pkg* free = nullptr;
    for (Pkg* i : inst_.versions(a.cp))
        if (!free && !rebuild_.contains(key_of(*i)) && matches(cfg_, *i, a, r.parent, true, may_rebuild(a, r.parent))) free = i;
    if (!free) free = best_ebuild(a, r.parent, true, false);
    if (!free) return false;
    auto it = learned_.find(key_of(*free));
    if (it == learned_.end()) return false;
    std::vector<Req> rivals;
    for (auto& l : it->second)
        if (!masked_.contains(l.parent) && !matches(cfg_, *free, *l.atom, l.parent, true)) rivals.push_back(l);
    return drop_binary(rivals);
}

// Backtracking: give up one of the packages whose requests cannot be met.
bool Resolver::drop_parent(const std::vector<Req>& reqs, const std::string& why) {
    if (drop_binary(reqs)) return true;
    if (opt_.backtrack >= 0 && masked_.size() >= size_t(opt_.backtrack)) return false;
    for (size_t i = reqs.size(); i-- > 0;) {
        Pkg* p = reqs[i].parent;
        if (!has_alternative(p)) continue;
        masked_.insert(p);
        why_masked_[p] = why;
        dirty_ = true;
        return true;
    }
    return false;
}

// The atom fits a visible ebuild except for its USE flags: assume the user will change them.
bool Resolver::try_use_change(const Req& r) {
    for (Pkg* p : tree_.versions(r.atom->cp)) {
        if (!matches(cfg_, *p, *r.atom, r.parent, false, may_rebuild(*r.atom, r.parent))) continue;
        if (!usable_ebuild(*p)) continue;
        cfg_.compute_flags(*p);
        bool ok = true;
        std::vector<std::pair<Flag*, bool>> change;
        for (auto& u : r.atom->use) {
            auto w = wanted(cfg_, u, r.parent);
            if (!w) continue;
            auto* f = const_cast<Flag*>(p->flag(u.flag));
            if (!f) {
                auto i = cfg_.implicit_flag(u.flag);
                bool have = i ? *i : u.dflt == '+';
                ok = ok && (i || u.dflt) && have == *w;
            } else if (f->on != *w) {
                auto it = forced_use_.find({p, std::string(f->name)});
                ok = ok && !f->fixed && it == forced_use_.end();
                change.push_back({f, *w});
            }
        }
        if (!ok || change.empty()) continue;
        for (auto [f, v] : change) {
            f->on = v;
            forced_use_[{p, std::string(f->name)}] = v;
        }
        look_again(p);
        dirty_ = true;
        return true;
    }
    return false;
}

// Nothing that fits is visible: take a masked one, the mildest reason first, and tell the user what that needs.
bool Resolver::try_unmask(const Req& r) {
    std::vector<int> levels;
    int can = 0;
    if (opt_.allow_license) levels.push_back(can |= MaskLicense);
    if (opt_.allow_keywords) levels.push_back(can |= MaskUnstable);
    if (opt_.allow_keywords && opt_.allow_masks) levels.push_back(can | MaskMissing);
    if (opt_.allow_masks) levels.push_back((can & ~MaskUnstable) | MaskPackage);
    if (opt_.allow_keywords && opt_.allow_masks) {
        levels.push_back(can | MaskPackage);
        levels.push_back(can | MaskPackage | MaskMissing);
    }
    for (int level : levels)
        for (Pkg* p : tree_.versions(r.atom->cp)) {
            if (cfg_.is_visible(*p) || (p->mask & ~level) || masked_.contains(p)) continue;
            if ((!opt_.exclude.empty() && excluded(*p)) || (opt_.refuse && opt_.refuse(*p))) continue;
            if (!matches(cfg_, *p, *r.atom, r.parent, false, may_rebuild(*r.atom, r.parent))) continue;
            if (opt_.usepkgonly && !has_binary(*p)) continue;
            p->visible = 1;
            unmasked_[p] = p->mask;
            dirty_ = true;
            return true;
        }
    return false;
}

std::vector<std::string> Resolver::chain(Pkg* p) const {
    std::vector<std::string> v;
    std::unordered_set<Pkg*> seen{p};
    while (v.size() < 20) {
        auto it = sel_.find(key_of(*p));
        if (it == sel_.end() || it->second.reqs.empty()) break;
        const Req* r = &it->second.reqs[0];
        for (auto& q : it->second.reqs) // the shortest way: straight to what was asked for
            if (!q.parent) r = &q;
        if (!r->parent) {
            v.push_back(r->atom->str() + " (argument)");
            break;
        }
        if (!seen.insert(r->parent).second) break;
        p = r->parent;
        v.push_back(p->cpv() + (p->repo < 0 ? "" : "::" + std::string(cfg_.repo_name(*p))));
    }
    return v;
}
std::string Resolver::trail(Pkg* p) const {
    std::string s;
    if (p)
        for (auto& x : chain(p)) s += (s.empty() ? "\n    wanted by " : " <- ") + x;
    return s;
}

void Resolver::list_changes() {
    auto newest = [&](Pkg* p, bool only_visible) {
        bool all = true, slot = true;
        for (Pkg* q : tree_.versions(p->cp))
            if (vercmp(q->ver, p->ver) > 0 && (!only_visible || cfg_.is_visible(*q))) all = false, slot = slot && q->slot != p->slot;
        return all ? ">=" + p->cpv() : slot ? ">=" + p->cpv() + ":" + std::string(p->slot) : "=" + p->cpv();
    };
    std::map<std::string, std::pair<Pkg*, std::string>> flags;
    for (auto& [k, v] : forced_use_) {
        auto it = sel_.find(key_of(*k.first));
        if (it == sel_.end() || it->second.pkg != k.first) continue;
        auto& f = flags[k.first->cpv()];
        f.first = k.first;
        f.second += (v ? " " : " -") + k.second;
    }
    auto remarks = [&](Pkg* p) {
        std::vector<std::string> v;
        for (auto& x : chain(p)) v.push_back("# required by " + x);
        return v;
    };
    std::map<std::string, Pkg*> masked;
    for (auto& [p, m] : unmasked_)
        if (auto it = sel_.find(key_of(*p)); it != sel_.end() && it->second.pkg == p) masked[p->cpv()] = p;
    for (auto& [n, p] : masked)
        if (p->mask & (MaskUnstable | MaskMissing)) res_.changes.push_back({"package.accept_keywords", "=" + n + " " + cfg_.keyword_hint(*p), remarks(p)});
    for (auto& [n, p] : masked)
        if (p->mask & MaskPackage) {
            auto r = remarks(p);
            for (auto& x : cfg_.mask_remark(*p)) r.push_back(x);
            res_.changes.push_back({"package.unmask", "=" + n, r});
        }
    for (auto& [n, f] : flags) res_.changes.push_back({"package.use", newest(f.first, true) + f.second, remarks(f.first)});
    for (auto& [n, p] : masked)
        if (p->mask & MaskLicense) {
            std::string l;
            for (auto& x : cfg_.missing_licenses(*p)) l += " " + x;
            res_.changes.push_back({"package.license", newest(p, false) + l, remarks(p)});
        }
}

std::string Resolver::unmet(const Req& r) {
    std::string s = r.atom->str() + "  (needed by " + who(r) + ")";
    auto& v = tree_.versions(r.atom->cp);
    if (v.empty()) return s + ": no ebuild";
    int shown = 0;
    for (Pkg* p : v) {
        if (!matches(cfg_, *p, *r.atom, r.parent, false, true)) continue;
        cfg_.is_visible(*p);
        cfg_.compute_flags(*p);
        std::string why = !p->visible ? "masked by " + p->mask_reason
                          : !matches(cfg_, *p, *r.atom, r.parent, true, true) ? "USE does not fit"
                                                                              : "conflicts with other requests";
        s += "\n    " + p->cpv() + ": " + why;
        if (!p->visible && (p->mask & MaskPackage) && !shown)
            for (auto& x : cfg_.mask_remark(*p)) s += "\n      " + x;
        if (++shown == 4) break;
    }
    if (!shown) s += ": no such version";
    return s + trail(r.parent);
}

void Resolver::add(Pkg* p, const Req& r, DepClass c) {
    std::string key = key_of(*p);
    if (r.parent) edges_[r.parent].push_back({p, c, r.atom});
    auto it = sel_.find(key);
    if (it == sel_.end()) {
        cfg_.compute_flags(*p);
        Sel& s = sel_[key];
        s.pkg = p;
        s.reqs.push_back(r);
        sel_cp_[p->cp].push_back(&s);
        push_deps(p);
        return;
    }
    Sel& s = it->second;
    s.reqs.push_back(r);
    if (s.pkg == p) return;
    if (matches(cfg_, *s.pkg, *r.atom, r.parent, true, may_rebuild(*r.atom, r.parent))) {
        if (r.parent) edges_[r.parent].back().child = s.pkg;
        return;
    }
    // Two requests, two packages, one slot.
    if (join(p->cp, p->slot, s.reqs)) {
        auto& l = learned_[key];
        for (auto& q : s.reqs)
            if (std::none_of(l.begin(), l.end(), [&](auto& x) { return x.atom == q.atom && x.parent == q.parent; }))
                l.push_back(q), dirty_ = true;
        if (dirty_) return;
    }
    std::vector<Req> hard;
    for (auto& q : s.reqs)
        if (!q.optional) hard.push_back(q);
    if (hard.size() < s.reqs.size() && join(p->cp, p->slot, hard)) {
        s.reqs = hard; // a build dependency of an installed package can wait
        return;
    }
    // Look for a culprit among the requests the other side cannot live with.
    std::vector<Req> fight;
    for (auto& q : hard)
        if (!matches(cfg_, *p, *q.atom, q.parent, true) || !matches(cfg_, *s.pkg, *q.atom, q.parent, true))
            fight.push_back(q);
    std::string why = "slot conflict on " + key;
    if (drop_parent(fight, why)) return;
    std::string msg = why + ":";
    for (size_t i = 0; i < fight.size() && i < 6; ++i)
        msg += "\n    " + fight[i].atom->str() + "  (needed by " + who(fight[i]) + ")" +
               (matches(cfg_, *p, *fight[i].atom, fight[i].parent, true) ? " fits " + p->cpv() : matches(cfg_, *s.pkg, *fight[i].atom, fight[i].parent, true) ? " fits " + s.pkg->cpv() : " fits neither");
    for (size_t i = 0; i < fight.size() && i < 2; ++i) msg += trail(fight[i].parent);
    if (std::find(res_.errors.begin(), res_.errors.end(), msg) == res_.errors.end()) res_.errors.push_back(msg);
}

void Resolver::decide(const Choice& c) {
    // Same preferences as Portage: the bin first, then the order in the ebuild, with some promotions.
    enum Bin { Preferred, NotInstalled, UseInGraph, UseInstalled, UseMissing, MaskedInstalled, MaskedSome, MaskedAny, Other };
    struct Score {
        int bin = Other;
        uint32_t node = 0;
        bool graph = true, slots = true, update = false;
        std::unordered_map<sv, Pkg*> best;
    };
    // Leaves an alternative would add, nested groups included.
    std::function<Score(uint32_t)> score;
    std::function<int32_t(uint32_t)> pick;
    std::function<void(uint32_t, std::vector<const Atom*>&)> leaves = [&](uint32_t i, std::vector<const Atom*>& out) {
        auto& n = c.dep->nodes[i];
        if (n.kind == DepNode::Leaf) {
            out.push_back(&c.dep->atoms[n.atom]);
        } else if (n.kind == DepNode::AnyOf || n.kind == DepNode::ExactlyOne) {
            if (int32_t k = pick(i); k >= 0) leaves(k, out);
        } else {
            if (n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse)
                if (flag_on(cfg_, *c.parent, n.text) != (n.kind == DepNode::IfUse)) return;
            children(*c.dep, i, [&](uint32_t k) { leaves(k, out); });
        }
    };
    score = [&](uint32_t i) {
        Score s;
        s.node = i;
        std::vector<const Atom*> at;
        leaves(i, at);
        std::erase_if(at, [](auto* a) { return a->blocker; });
        bool avail = true, use_ok = true, use_free = true, inst = true;
        bool all = true, some = false, any = false; // installed: whole atoms, or just the name
        bool itself = false;                        // a compiler that would have to be there to build itself
        for (auto* a : at) {
            bool virt = a->cp.starts_with("virtual/");
            Pkg* exact = nullptr;
            Pkg* loose = nullptr;
            for (Pkg* p : inst_.versions(a->cp))
                if (matches(cfg_, *p, *a, c.parent, false, true)) {
                    if (!loose) loose = p;
                    if (!exact && matches(cfg_, *p, *a, c.parent, true, true)) exact = p;
                }
            bool named = !inst_.versions(a->cp).empty();
            all = all && exact;
            some = some || exact;
            any = any || named;
            inst = inst && (named || virt);
            Pkg* e = best_ebuild(*a, c.parent, true);
            Pkg* p = e && !(exact && keep_installed(*exact, *e)) ? e : exact;
            if (!p) {
                use_ok = false;
                p = best_ebuild(*a, c.parent, false);
                if (p) {
                    cfg_.compute_flags(*p);
                    for (auto& u : a->use)
                        if (auto w = wanted(cfg_, u, c.parent))
                            if (auto* f = p->flag(u.flag); f && f->on != *w && f->fixed) use_free = false;
                } else {
                    p = loose;
                }
            }
            if (!p) {
                avail = false;
                continue;
            }
            if ((c.cls == DEPEND || c.cls == BDEPEND) && !exact && c.parent && !c.parent->installed && !has_binary(*c.parent) &&
                p->cp == c.parent->cp && p->slot == c.parent->slot)
                itself = true;
            bool g = false;
            if (auto it = sel_cp_.find(sv(a->cp)); it != sel_cp_.end())
                for (Sel* x : it->second) g = g || matches(cfg_, *x->pkg, *a, c.parent, true, true);
            s.graph = s.graph && (g || virt);
            Pkg* old = inst_.in_slot(p->cp, p->slot);
            s.slots = s.slots && (old || virt);
            s.update = s.update || (opt_.update && opt_.deep && !(old && old->ver == p->ver));
            Pkg*& b = s.best[p->cp];
            if (!b || vercmp(p->ver, b->ver) > 0) b = p;
        }
        s.slots = s.slots && inst;
        if (!avail) s.bin = all ? MaskedInstalled : some ? MaskedSome : any ? MaskedAny : Other;
        else if (use_ok) s.bin = s.graph || inst ? Preferred : NotInstalled;
        else if (!use_free) s.bin = Other;
        else s.bin = s.graph ? UseInGraph : s.slots ? UseInstalled : UseMissing;
        if (itself) s.bin = Other; // Portage gets there by going back once it finds the circle
        if (!avail) s.graph = false, s.slots = all;
        return s;
    };
    auto promoted = [](const Score& a, const Score& b) { // should a, listed later, go before b?
        if (a.slots && !b.slots && !b.update) return true;
        bool up = false, down = false;
        for (auto& [cp, x] : a.best)
            if (auto it = b.best.find(cp); it != b.best.end()) {
                int v = vercmp(x->ver, it->second->ver);
                up = up || v > 0;
                down = down || v < 0;
            }
        return (up && !down) || (a.graph && !b.graph && !(down && !up));
    };
    pick = [&](uint32_t g) -> int32_t {
        std::vector<Score> v;
        children(*c.dep, g, [&](uint32_t k) {
            auto& n = c.dep->nodes[k];
            if ((n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) &&
                flag_on(cfg_, *c.parent, n.text) != (n.kind == DepNode::IfUse))
                return;
            Score s = score(k);
            size_t at = 0; // choices stay grouped by bin
            while (at < v.size() && v[at].bin < s.bin) ++at;
            while (at < v.size() && v[at].bin == s.bin && !promoted(s, v[at])) ++at;
            v.insert(v.begin() + at, std::move(s));
        });
        return v.empty() ? -1 : int32_t(v[0].node);
    };
    int32_t k = pick(c.node);
    if (k < 0) return;
    std::vector<const Atom*> at;
    leaves(k, at);
    for (auto* a : at) need({a, c.parent, c.optional}, c.cls);
}

void Resolver::pass(const std::vector<Atom>& args, const std::vector<Atom>& sets) {
    sel_.clear();
    sel_cp_.clear();
    todo_.clear();
    choices_.clear();
    blockers_.clear();
    edges_.clear();
    res_.errors.clear();
    renewed_.clear();
    dirty_ = false;
    // What was asked for is settled before any dependency can hold on to an installed version.
    std::vector<Req> roots;
    for (auto& a : args) roots.push_back({&a, nullptr});
    for (auto& a : pulled_) roots.push_back({&a, nullptr});
    for (auto& a : sets) roots.push_back({&a, nullptr});
    for (auto& r : roots) take(r, RDEPEND);
    for (Pkg* b : builders_)
        for (DepClass c : {DEPEND, BDEPEND, IDEPEND}) {
            if (c != IDEPEND && has_binary(*b)) continue;
            if (c == DEPEND && opt_.no_old_depend && b->eapi < "7") continue;
            if (auto& d = deps(*b, c); d.ok) walk(b, d, 0, c, false);
            else res_.errors.push_back("cannot parse the dependencies of " + b->cpv());
        }
    while (!todo_.empty() || !choices_.empty()) {
        if (todo_.empty()) { // any-of groups last, when most of the graph is known
            Choice c = choices_.back();
            choices_.pop_back();
            decide(c);
            continue;
        }
        auto [r, cls] = todo_.back();
        todo_.pop_back();
        take(r, cls);
    }
}

void Resolver::take(const Req& r, DepClass cls) {
    if (Pkg* p = choose(r)) {
        add(p, r, cls);
        // The parent was built against another subslot, so it has to be built again. What counts is the package in the plan:
        // another request may have settled the slot already.
        if (auto s = sel_.find(key_of(*p)); may_rebuild(*r.atom, r.parent) && (s == sel_.end() ? p : s->second.pkg)->subslot != r.atom->subslot)
            if (rebuild_.emplace(key_of(*r.parent), r.parent).second) dirty_ = true;
        return;
    }
    if (r.optional) return;
    if (opt_.allow_use && !r.atom->use.empty() && try_use_change(r)) return;
    if (drop_rival(r)) return;
    if (drop_parent({r}, "unsatisfied dependency " + r.atom->str())) return;
    if (try_unmask(r)) return;
    std::string m = "unsatisfied: " + unmet(r);
    if (std::find(res_.errors.begin(), res_.errors.end(), m) == res_.errors.end()) res_.errors.push_back(m);
}

// ---- packages outside the graph --------------------------------------------
Pkg* Resolver::final_match(const Atom& a, Pkg* parent, bool old_state) {
    for (Pkg* i : inst_.versions(a.cp))
        if ((old_state || !sel_.contains(key_of(*i))) && matches(cfg_, *i, a, parent, true)) return i;
    if (!old_state)
        if (auto it = sel_cp_.find(sv(a.cp)); it != sel_cp_.end())
            for (Sel* s : it->second)
                if (matches(cfg_, *s->pkg, a, parent, true)) return s->pkg;
    return nullptr;
}

bool Resolver::satisfied(const Dep& d, uint32_t i, Pkg* parent, bool old_state) {
    auto& n = d.nodes[i];
    if (n.kind == DepNode::Leaf) return d.atoms[n.atom].blocker || final_match(d.atoms[n.atom], parent, old_state);
    if ((n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) &&
        flag_on(cfg_, *parent, n.text) != (n.kind == DepNode::IfUse))
        return true;
    bool all = true, any = false;
    children(d, i, [&](uint32_t k) {
        if (satisfied(d, k, parent, old_state)) any = true;
        else all = false;
    });
    return n.kind == DepNode::AnyOf ? any : all;
}

// Installed packages reachable from @world; the rest is what depclean would remove.
std::unordered_set<Pkg*> Resolver::required_installed() {
    std::unordered_set<Pkg*> seen;
    std::vector<Pkg*> stack;
    auto visit = [&](const Atom& a, Pkg* parent) {
        for (Pkg* i : inst_.versions(a.cp))
            if (matches(cfg_, *i, a, parent, false, true)) {
                if (seen.insert(i).second) stack.push_back(i);
                break;
            }
    };
    for (auto& a : *world_) visit(a, nullptr);
    while (!stack.empty()) {
        Pkg* p = stack.back();
        stack.pop_back();
        for (DepClass c : {RDEPEND, PDEPEND, IDEPEND})
            if (here(c))
                for (auto& a : deps(*p, c).atoms)
                    if (!a.blocker) visit(a, p);
    }
    return seen;
}

void Resolver::check_reverse() {
    std::unordered_set<sv> changed;
    for (auto& [k, s] : sel_)
        if (!s.pkg->installed) changed.insert(s.pkg->cp);
    if (changed.empty()) return;
    for (Pkg* p : required_installed()) {
        // Those in the graph are looked after there, unless it stays as it is and only --deep looks further.
        if (auto it = sel_.find(key_of(*p)); it != sel_.end() && (it->second.pkg != p || opt_.deep)) continue;
        for (DepClass c : {RDEPEND, PDEPEND, IDEPEND}) {
            if (!here(c)) continue;
            auto& d = deps(*p, c);
            if (std::none_of(d.atoms.begin(), d.atoms.end(), [&](auto& a) { return changed.contains(sv(a.cp)); }))
                continue;
            children(d, 0, [&](uint32_t i) {
                if (satisfied(d, i, p, false) || !satisfied(d, i, p, true)) return;
                uint32_t end = d.nodes[i].kind == DepNode::Leaf ? i + 1 : d.nodes[i].end;
                for (uint32_t k = i; k < end; ++k) {
                    if (d.nodes[k].kind != DepNode::Leaf) continue;
                    auto& a = d.atoms[d.nodes[k].atom];
                    Pkg* was = final_match(a, p, true);
                    if (!was || a.blocker || final_match(a, p, false)) continue;
                    std::string key = key_of(*was);
                    if (may_rebuild(a, p) && rebuild_.emplace(key_of(*p), p).second) {
                        Atom self;
                        self.cp = p->cp;
                        self.slot = p->slot;
                        if (best_ebuild(self, nullptr, true)) {
                            pulled_.push_back(self);
                            dirty_ = true;
                            return;
                        }
                    }
                    Req r{&a, p};
                    auto reqs = sel_[key].reqs;
                    reqs.push_back(r);
                    auto& l = learned_[key];
                    bool known = std::any_of(l.begin(), l.end(), [&](auto& x) { return x.atom == &a; });
                    if (!known && join(was->cp, was->slot, reqs)) {
                        l.push_back(r);
                        dirty_ = true;
                    } else if (!drop_parent(reqs, "would break " + p->cpv())) {
                        res_.errors.push_back("would break the installed " + p->cpv() + ", which needs " + a.str());
                    }
                    return;
                }
            });
        }
    }
}

// Requests learned from a package that is no longer in the graph must not bind.
bool Resolver::drop_stale() {
    // An earlier pass may have tried a newer library that the plan does without in the end. What was learned about that
    // library has to be known in the next pass, so it goes only after this.
    if (std::erase_if(rebuild_, [&](const auto& kv) {
               auto& [key, p] = kv;
               if (std::any_of(pulled_.begin(), pulled_.end(), [&](auto& a) { return a.cp == p->cp && a.slot == p->slot; })) return false;
               for (int c = 0; c < DEP_CLASSES; ++c)
                   for (auto& a : deps(*p, DepClass(c)).atoms)
                       if (!a.blocker && built_slot_op(a, p) && !final_match(a, p, false)) return false;
               can_rebuild_[p] = false; // else it lets the newer one in again, and its binary package does not
               return true;
           }) > 0)
        return true;
    bool any = false;
    for (auto& [k, l] : learned_)
        any |= std::erase_if(l, [&](const Req& r) {
                   if (!r.parent || std::find(builders_.begin(), builders_.end(), r.parent) != builders_.end()) return false;
                   auto it = sel_.find(key_of(*r.parent));
                   if (it == sel_.end()) return !r.parent->installed;
                   return it->second.pkg != r.parent;
               }) > 0;
    return any;
}

// Would anything reachable from @world miss the package once the plan is carried out?
bool Resolver::still_needed(Pkg* gone) {
    std::unordered_set<Pkg*> seen;
    std::vector<Pkg*> stack;
    bool needed = false;
    auto visit = [&](const Atom& a, Pkg* parent) {
        Pkg* i = final_match(a, parent, false);
        if (i == gone) {
            for (Pkg* o : inst_.versions(a.cp)) // another version may do as well
                if (o != gone && !sel_.contains(key_of(*o)) && matches(cfg_, *o, a, parent, true)) i = o;
            needed = needed || i == gone;
        }
        if (i && i != gone && seen.insert(i).second) stack.push_back(i);
    };
    std::function<void(const Dep&, uint32_t, Pkg*)> walk = [&](const Dep& d, uint32_t g, Pkg* p) {
        children(d, g, [&](uint32_t k) {
            auto& n = d.nodes[k];
            if (n.kind == DepNode::Leaf) {
                if (!d.atoms[n.atom].blocker) visit(d.atoms[n.atom], p);
            } else if (n.kind == DepNode::AnyOf) {
                uint32_t pick = 0;
                children(d, k, [&](uint32_t c) {
                    if (!satisfied(d, c, p, false)) return;
                    bool uses = false;
                    uint32_t end = d.nodes[c].kind == DepNode::Leaf ? c + 1 : d.nodes[c].end;
                    for (uint32_t x = c; x < end; ++x)
                        uses = uses || (d.nodes[x].atom >= 0 && d.atoms[d.nodes[x].atom].cp == gone->cp);
                    if (!pick || !uses) pick = pick && uses ? pick : c;
                });
                if (!pick) return;
                if (d.nodes[pick].kind == DepNode::Leaf) visit(d.atoms[d.nodes[pick].atom], p);
                else walk(d, pick, p);
            } else if ((n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) ||
                       flag_on(cfg_, *p, n.text) == (n.kind == DepNode::IfUse)) {
                walk(d, k, p);
            }
        });
    };
    for (auto& a : *world_) visit(a, nullptr);
    for (auto& [k, s] : sel_)
        if (!s.pkg->installed && seen.insert(s.pkg).second) stack.push_back(s.pkg);
    while (!stack.empty() && !needed) {
        Pkg* p = stack.back();
        stack.pop_back();
        for (DepClass c : {RDEPEND, PDEPEND, IDEPEND}) walk(deps(*p, c), 0, p);
    }
    return needed;
}

void Resolver::check_blockers() {
    StrSet seen;
    uninstalls_.clear();
    auto hit = [&](Pkg* p, const Req& r) {
        if (p == r.parent || (p->cp == r.parent->cp && p->slot == r.parent->slot)) return;
        if (!matches(cfg_, *p, *r.atom, r.parent, true)) return;
        std::string m = r.atom->str() + "  (" + who(r) + " blocks " + p->cpv() +
                        (p->installed ? " (installed)" : "") + ")";
        if (!seen.insert(m).second) return;
        // "!!" forbids even a moment together; whether the other one may go is then for the user to say.
        if (p->installed && r.parent && !r.parent->installed && r.atom->blocker == 1 && !still_needed(p)) uninstalls_.push_back({r.parent, p});
        else if (!p->installed && r.parent && r.parent->installed && r.atom->blocker == 1 && !still_needed(r.parent)) uninstalls_.push_back({p, r.parent});
        else res_.blocks.push_back(m);
    };
    for (auto& r : blockers_) {
        if (auto it = sel_cp_.find(sv(r.atom->cp)); it != sel_cp_.end())
            for (Sel* s : it->second) hit(s->pkg, r);
        for (Pkg* i : inst_.versions(r.atom->cp))
            if (!sel_.contains(key_of(*i))) hit(i, r);
    }
    // Packages that stay as they are may object to a new one, too.
    for (Pkg* p : inst_.all) {
        auto it = sel_.find(key_of(*p));
        if (it != sel_.end() && it->second.pkg != p) continue; // it is replaced
        for (DepClass c : {RDEPEND, PDEPEND, IDEPEND}) {
            if (!here(c)) continue;
            if (p->dep_text[c].find('!') == sv::npos) continue;
            const Dep& d = deps(*p, c);
            std::function<void(uint32_t)> look = [&](uint32_t g) { // only where the conditions hold
                children(d, g, [&](uint32_t i) {
                    auto& n = d.nodes[i];
                    if (n.kind != DepNode::Leaf) {
                        if ((n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) || flag_on(cfg_, *p, n.text) == (n.kind == DepNode::IfUse)) look(i);
                        return;
                    }
                    auto& a = d.atoms[n.atom];
                    if (!a.blocker) return;
                    auto s = sel_cp_.find(sv(a.cp));
                    if (s == sel_cp_.end()) return;
                    Req r{&a, p};
                    for (Sel* x : s->second)
                        if (!x->pkg->installed) hit(x->pkg, r);
                });
            };
            look(0);
        }
    }
}

void Resolver::check_required_use(Pkg* p) {
    if (p->required_use.empty()) return;
    Dep d = parse_words(p->required_use);
    std::function<bool(uint32_t)> ok = [&](uint32_t i) {
        auto& n = d.nodes[i];
        if (n.kind == DepNode::Leaf) {
            bool neg = n.text[0] == '!';
            return flag_on(cfg_, *p, sv(n.text).substr(neg)) != neg;
        }
        if ((n.kind == DepNode::IfUse || n.kind == DepNode::IfNotUse) &&
            flag_on(cfg_, *p, n.text) != (n.kind == DepNode::IfUse))
            return true;
        int yes = 0, all = 0;
        children(d, i, [&](uint32_t k) { ++all, yes += ok(k); });
        switch (n.kind) {
        case DepNode::AnyOf: return yes > 0 || !all;
        case DepNode::ExactlyOne: return yes == 1 || !all;
        case DepNode::AtMostOne: return yes <= 1;
        default: return yes == all;
        }
    };
    children(d, 0, [&](uint32_t i) {
        if (ok(i)) return;
        std::string t = d.nodes[i].text;
        res_.errors.push_back("REQUIRED_USE of " + p->cpv() + " is not met" + (t.empty() ? "" : " at " + t) + ": " +
                              std::string(p->required_use));
    });
}

// ---- merge order -----------------------------------------------------------
void Resolver::order() {
    std::vector<Pkg*> todo;
    for (auto& [k, s] : sel_)
        if (!s.pkg->installed) todo.push_back(s.pkg);
    std::sort(todo.begin(), todo.end(), [](Pkg* a, Pkg* b) { return a->cp != b->cp ? a->cp < b->cp : vercmp(a->ver, b->ver) < 0; });
    std::unordered_map<Pkg*, int> id;
    for (size_t i = 0; i < todo.size(); ++i) id[todo[i]] = i;
    // Strength: 0 PDEPEND, 1 through installed packages that stay, 2 RDEPEND that something installed meets, 3 RDEPEND,
    // 4 build dependency likewise, 5 one with only something installed that lacks a part of what is asked for, 6 with nothing.
    struct E {
        int to, w;
    };
    std::vector<std::vector<E>> g(todo.size());
    for (size_t i = 0; i < todo.size(); ++i)
        for (auto& e : edges_[todo[i]]) {
            auto it = id.find(e.child);
            if (it == id.end() || it->second == int(i)) continue;
            // An older one that is there will do, but only if it is all that is asked for: a library without its 32-bit half is not.
            bool usable = std::ranges::any_of(inst_.versions(e.child->cp), [&](Pkg* o) { return matches(cfg_, *o, *e.atom, todo[i], true); });
            bool build = e.cls == DEPEND || e.cls == BDEPEND;
            g[i].push_back({it->second, e.cls == PDEPEND || (build && !todo[i]->binary.empty()) ? 0 : build ? (usable ? 4 : inst_.in_slot(e.child->cp, e.child->slot) ? 5 : 6) : usable ? 2 : 3});
        }
    // What an installed package that stays needs to run is needed by those who use it, too: nothing is built against
    // libraries that are replaced meanwhile.
    std::unordered_map<Pkg*, int> kept;
    std::vector<std::vector<Pkg*>> runs_with;
    std::function<int(Pkg*)> keep = [&](Pkg* p) {
        auto [it, fresh] = kept.try_emplace(p, int(runs_with.size()));
        if (!fresh) return it->second;
        int k = it->second;
        std::vector<Pkg*> v;
        auto take = [&](Pkg* c) {
            if (c && c != p && std::find(v.begin(), v.end(), c) == v.end()) v.push_back(c);
        };
        if (auto e = edges_.find(p); e != edges_.end()) {
            for (auto& x : e->second)
                if (x.cls == RDEPEND) take(x.child);
        } else { // only --deep has looked into it
            const Dep& d = deps(*p, RDEPEND);
            std::function<void(uint32_t)> look = [&](uint32_t at) {
                children(d, at, [&](uint32_t i) {
                    auto& n = d.nodes[i];
                    if (n.kind == DepNode::Leaf) {
                        if (!d.atoms[n.atom].blocker) take(final_match(d.atoms[n.atom], p, false));
                    } else if ((n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) || flag_on(cfg_, *p, n.text) == (n.kind == DepNode::IfUse)) {
                        look(i); // of a choice whatever is there: too early does no harm
                    }
                });
            };
            look(0);
        }
        runs_with.push_back(std::move(v));
        return k;
    };
    std::vector<int> seen;
    for (size_t i = 0; i < todo.size(); ++i) {
        std::vector<int> stack;
        std::set<int> direct;
        auto visit = [&](Pkg* p) {
            int k = keep(p);
            if (seen.size() <= size_t(k)) seen.resize(k + 1, -1);
            if (seen[k] != int(i)) seen[k] = int(i), stack.push_back(k);
        };
        for (auto& e : g[i]) direct.insert(e.to);
        for (auto& e : edges_[todo[i]])
            if (e.cls != PDEPEND && (todo[i]->binary.empty() || (e.cls != DEPEND && e.cls != BDEPEND)) && e.child && e.child->installed) visit(e.child);
        while (!stack.empty()) {
            int k = stack.back();
            stack.pop_back();
            for (size_t x = 0; x < runs_with[k].size(); ++x) {
                Pkg* c = runs_with[k][x];
                if (c->installed) visit(c);
                else if (auto it = id.find(c); it != id.end() && it->second != int(i) && direct.insert(it->second).second) g[i].push_back({it->second, 1});
            }
        }
    }
    // A package that may not even be built next to an old version waits for the new one.
    for (auto& r : blockers_) {
        auto me = id.find(r.parent);
        if (r.atom->blocker != 2 || me == id.end()) continue;
        for (Pkg* o : inst_.versions(r.atom->cp)) {
            auto s = sel_.find(key_of(*o));
            if (s == sel_.end() || s->second.pkg == o || !matches(cfg_, *o, *r.atom, r.parent, true)) continue;
            if (auto it = id.find(s->second.pkg); it != id.end() && it->second != me->second) g[me->second].push_back({it->second, 3});
        }
    }
    std::vector<int> out;
    // Tarjan gives components with dependencies first; inside a cycle, drop the weakest edges and repeat.
    std::function<void(const std::vector<int>&, int)> emit = [&](const std::vector<int>& nodes, int level) {
        std::unordered_map<int, int> num, low;
        for (int n : nodes) num[n] = -1;
        std::vector<int> st;
        std::unordered_set<int> on;
        int counter = 0;
        std::function<void(int)> dfs = [&](int v) {
            num[v] = low[v] = counter++;
            st.push_back(v);
            on.insert(v);
            for (auto& e : g[v]) {
                auto it = num.find(e.to);
                if (e.w < level || it == num.end()) continue;
                if (it->second < 0) dfs(e.to), low[v] = std::min(low[v], low[e.to]);
                else if (on.contains(e.to)) low[v] = std::min(low[v], num[e.to]);
            }
            if (low[v] != num[v]) return;
            std::vector<int> comp;
            for (;;) {
                int w = st.back();
                st.pop_back();
                on.erase(w);
                comp.push_back(w);
                if (w == v) break;
            }
            if (comp.size() == 1) {
                out.push_back(v);
            } else if (level < 6) {
                std::sort(comp.begin(), comp.end());
                if (level == 5) { // emerge gives up here; most of them can do without the missing part
                    std::string m = "need each other to be built, the installed ones have to do for the first:";
                    for (int w : comp) m += "\n    " + todo[w]->cpv();
                    res_.remarks.push_back(m);
                }
                emit(comp, level + 1);
            } else {
                std::string m = "circular build dependencies:";
                for (int w : comp) m += "\n    " + todo[w]->cpv(), out.push_back(w);
                res_.errors.push_back(m);
            }
        };
        for (int n : nodes)
            if (num[n] < 0) dfs(n);
    };
    std::vector<int> all(todo.size());
    for (size_t i = 0; i < all.size(); ++i) all[i] = i;
    emit(all, 0);
    std::vector<int> place(todo.size(), -1);
    for (size_t k = 0; k < out.size(); ++k) place[out[k]] = k;
    for (int i : out) {
        Pkg* p = todo[i];
        Merge m;
        for (auto& e : g[i])
            if (e.w > 0 && place[e.to] < place[i] && std::find(m.needs.begin(), m.needs.end(), place[e.to]) == m.needs.end())
                m.needs.push_back(place[e.to]);
        for (auto& [by, gone] : uninstalls_)
            if (by == p) m.uninstall.push_back(gone);
        m.pkg = p;
        m.old = inst_.in_slot(p->cp, p->slot);
        m.new_slot = !m.old && !inst_.versions(p->cp).empty();
        m.rebuild = m.old && m.old->ver == p->ver && rebuild_.contains(key_of(*p));
        for (auto& r : sel_[key_of(*p)].reqs) m.why.push_back(r.atom->str() + "  (" + who(r) + ")");
        res_.merges.push_back(m);
    }
    for (int i : out)
        for (auto& e : g[i])
            if (auto& v = res_.merges[place[e.to]].parents; std::find(v.begin(), v.end(), place[i]) == v.end()) v.push_back(place[i]);
}

Result Resolver::solve(const std::vector<Atom>& args, const std::vector<Atom>& sets, const std::vector<Atom>& world,
                       const std::vector<Pkg*>& builders) {
    res_ = {};
    builders_ = builders;
    world_ = &world;
    int drops = 0;
    for (;;) {
        ++res_.passes;
        pass(args, sets);
        if (!dirty_) check_reverse();
        if (!dirty_ && (drops >= 3 || !drop_stale())) break;
        if (!dirty_) ++drops;
        if (res_.passes >= opt_.tries) {
            res_.errors.push_back("gave up after " + std::to_string(opt_.tries) + " passes");
            break;
        }
    }
    res_.graph = sel_.size();
    // Asked for by name means built again; when something holds on to the installed one, that has to be said.
    if (!opt_.update && !opt_.noreplace && !opt_.installed_only && !opt_.newuse && !opt_.changed_use && !opt_.newrepo && !opt_.changed_deps && !opt_.changed_slot)
        for (auto& a : args) {
            Pkg* stays = nullptr;
            bool merged = false;
            if (auto it = sel_cp_.find(sv(a.cp)); it != sel_cp_.end())
                for (Sel* s : it->second) (s->pkg->installed ? stays = s->pkg : nullptr), merged = merged || !s->pkg->installed;
            if (stays && !merged) res_.errors.push_back(a.str() + " cannot be merged: other packages need the installed " + stays->cpv());
        }
    check_blockers();
    for (auto& [k, s] : sel_)
        if (!s.pkg->installed) check_required_use(s.pkg);
        else res_.kept.push_back(s.pkg);
    list_changes();
    for (auto& [p, why] : why_masked_) res_.skipped.push_back(p->cpv() + ": " + why);
    std::sort(res_.skipped.begin(), res_.skipped.end());
    order();
    return std::move(res_);
}
} // namespace rp
