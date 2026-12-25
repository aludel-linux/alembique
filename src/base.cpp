// The base and the ports: packages from elsewhere may use the base, never change it or become part of it.
#include "base.hpp"

#include "sys.hpp"

#include <algorithm>
#include <set>

namespace rp {
Base Base::read(const Config& c) {
    Base b;
    const std::string file = "/etc/alembique/base.conf";
    auto t = Config::text_of(c.conf(file));
    if (!t) return b;
    b.on = true;
    b.atoms = c.system_set;
    each_line(*t, [&](sv l) {
        l = trim(l.substr(0, l.find('#')));
        auto w = words(l);
        if (w.empty()) return;
        if (w[0] == "repos") {
            for (size_t i = 1; i < w.size(); ++i) {
                if (c.repo_index(w[i]) < 0) fail(file + ": there is no repository " + std::string(w[i]));
                b.repos.emplace_back(w[i]);
            }
        } else if (auto a = parse_atom(l); a && !a->blocker) b.atoms.push_back(std::move(*a));
        else fail(file + ": not a valid package: " + std::string(l));
    });
    if (b.repos.empty() && c.main_repo >= 0) b.repos.push_back(c.repos[c.main_repo].name);
    return b;
}
bool Base::may_come_from(const Config& c, const Pkg& p) const {
    return std::find(repos.begin(), repos.end(), c.repo_name(p)) != repos.end();
}

std::unordered_set<Pkg*> Base::members(const Config& c, const Versions& versions) const {
    std::unordered_set<Pkg*> in;
    std::vector<Pkg*> todo;
    auto pick = [&](const Atom& a, Pkg* parent, bool own) -> Pkg* {
        Pkg* other = nullptr;
        for (Pkg* p : versions(a.cp)) {
            if (!matches(c, *p, a, parent, false, true)) continue;
            if (may_come_from(c, *p)) return p;
            if (!other) other = p;
        }
        return own ? nullptr : other;
    };
    auto visit = [&](const Atom& a, Pkg* parent) {
        if (Pkg* p = pick(a, parent, false); p && in.insert(p).second) todo.push_back(p);
    };
    for (auto& a : atoms) visit(a, nullptr);
    while (!todo.empty()) {
        Pkg* p = todo.back();
        todo.pop_back();
        for (DepClass k : {RDEPEND, PDEPEND, IDEPEND}) {
            const Dep& d = deps_of(*p, k);
            auto counts = [&](const DepNode& n) { return (n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) || flag_on(c, *p, n.text) == (n.kind == DepNode::IfUse); };
            std::function<bool(uint32_t, bool)> met = [&](uint32_t i, bool own) {
                auto& n = d.nodes[i];
                if (n.kind == DepNode::Leaf) return n.atom < 0 || d.atoms[n.atom].blocker || pick(d.atoms[n.atom], p, own);
                if (!counts(n)) return true;
                bool all = true, any = false;
                children(d, i, [&](uint32_t j) { met(j, own) ? any = true : all = false; });
                return n.kind == DepNode::AnyOf ? any : all;
            };
            std::function<void(uint32_t)> look = [&](uint32_t i) {
                auto& n = d.nodes[i];
                if (n.kind == DepNode::Leaf) {
                    if (n.atom >= 0 && !d.atoms[n.atom].blocker) visit(d.atoms[n.atom], p);
                } else if (n.kind == DepNode::AnyOf) {
                    std::vector<uint32_t> v;
                    children(d, i, [&](uint32_t j) { v.push_back(j); });
                    for (bool own : {true, false})
                        for (uint32_t j : v)
                            if (met(j, own)) return look(j);
                } else if (counts(n)) children(d, i, look);
            };
            children(d, 0, look);
        }
    }
    return in;
}

void Base::bind(const Config& c, const Installed& inst, Options& o, bool open) const {
    std::set<std::string, std::less<>> slots, names; // of the installed base; what the base asks for by name
    for (Pkg* p : members(c, as_installed(inst))) {
        slots.insert(p->slot_key());
        if (open) continue;
        Atom x;
        x.cp = p->cp, x.slot = p->slot;
        o.exclude.push_back(std::move(x));
    }
    for (auto& a : atoms) names.emplace(a.cp);
    o.refuse = [this, &c, slots = std::move(slots), names = std::move(names)](const Pkg& p) {
        return !may_come_from(c, p) && (names.contains(p.cp) || slots.contains(p.slot_key()));
    };
}

std::vector<std::string> Base::objections(const Config& c, const Installed& inst, const std::vector<Merge>& plan, bool open) const {
    std::vector<std::string> r;
    auto now = members(c, as_installed(inst)), then = members(c, as_planned(inst, plan));
    for (auto& m : plan) {
        if (m.host) continue;
        std::string name = m.pkg->cpv() + "::" + std::string(c.repo_name(*m.pkg));
        if (then.contains(m.pkg) && !may_come_from(c, *m.pkg)) r.push_back(name + " would become part of the base, which only takes packages from " + join(repos, ", "));
        if (open) continue;
        if (m.old && now.contains(m.old)) r.push_back(name + " would replace " + m.old->cpv() + " of the base");
        for (Pkg* u : m.uninstall)
            if (now.contains(u)) r.push_back(name + " would remove " + u->cpv() + " of the base");
    }
    return r;
}

Base::Versions as_installed(const Installed& i) {
    return [&i](sv cp) { return i.versions(cp); };
}
Base::Versions as_planned(const Installed& inst, const std::vector<Merge>& plan) {
    std::unordered_map<sv, std::vector<Pkg*>> more; // names are interned, but compare as text here
    std::unordered_set<Pkg*> gone;
    for (auto& m : plan) {
        if (m.host) continue;
        more[m.pkg->cp].push_back(m.pkg);
        if (m.old) gone.insert(m.old);
        gone.insert(m.uninstall.begin(), m.uninstall.end());
    }
    return [&inst, more = std::move(more), gone = std::move(gone)](sv cp) {
        std::vector<Pkg*> v;
        if (auto it = more.find(cp); it != more.end()) v = it->second;
        for (Pkg* p : inst.versions(cp))
            if (!gone.contains(p)) v.push_back(p);
        return v;
    };
}
} // namespace rp
