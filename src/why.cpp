// "alm why": where an installed package came from, what holds it, and who set its flags.
#include "extras.hpp"

#include "version.hpp"

#include <algorithm>
#include <ctime>
#include <deque>
#include <unistd.h>

namespace rp {
namespace {
const char* const kinds[] = {"to build", "to build", "to run", "to install", "later"};
} // namespace

Users users_of(const Config& c, const Installed& inst) {
    Users users;
    for (Pkg* p : inst.all)
        for (int k = 0; k < DEP_CLASSES; ++k) {
            const Dep& d = deps_of(*p, DepClass(k));
            std::function<void(uint32_t)> look = [&](uint32_t g) {
                children(d, g, [&](uint32_t i) {
                    auto& n = d.nodes[i];
                    if (n.kind != DepNode::Leaf) {
                        if ((n.kind != DepNode::IfUse && n.kind != DepNode::IfNotUse) || flag_on(c, *p, n.text) == (n.kind == DepNode::IfUse)) look(i);
                        return;
                    }
                    if (n.atom < 0) return;
                    auto& a = d.atoms[n.atom];
                    if (a.blocker) return;
                    for (Pkg* q : inst.versions(a.cp))
                        if (q != p && matches(c, *q, a, p, false, true)) users[q].push_back({p, k, &a});
                });
            };
            look(0);
        }
    return users;
}
int explain(const Config& c, Tree& tree, const Installed& inst, const std::vector<Atom>& what, const std::vector<Atom>& wanted, const std::vector<Atom>& system) {
    bool col = colours(1);
    const char *bold = col ? "\033[1m" : "", *dim = col ? "\033[2m" : "", *green = col ? "\033[32m" : "", *red = col ? "\033[31m" : "", *off = col ? "\033[0m" : "";
    Users users = users_of(c, inst);
    auto in = [&](const Pkg& p, const std::vector<Atom>& v) {
        return std::any_of(v.begin(), v.end(), [&](auto& a) { return a.cp == p.cp && matches(c, p, a, nullptr, false, true); });
    };
    BuildTimes times(c);
    int bad = 0;
    for (auto& x : what) {
        std::vector<Pkg*> found;
        for (Pkg* p : inst.versions(x.cp))
            if (matches(c, *p, x, nullptr, true)) found.push_back(p);
        if (found.empty()) {
            std::printf("%s is not installed.\n", x.str().c_str());
            bad = 1;
            continue;
        }
        for (Pkg* p : found) {
            auto field = [&](const char* f) { return std::string(trim(read_file(p->dir + "/" + f).value_or(""))); };
            std::printf("%s%s%s:%s::%s\n", bold, p->cpv().c_str(), off, std::string(p->slot).c_str(), field("repository").c_str());
            if (auto d = field("DESCRIPTION"); !d.empty()) std::printf("  %s\n", d.c_str());
            bool mine = in(*p, wanted), sys = in(*p, system);
            auto& u = users[p];
            std::sort(u.begin(), u.end(), [](auto& a, auto& b) { return std::pair(a.from->cpv(), a.cls) < std::pair(b.from->cpv(), b.cls); });
            if (mine) std::printf("  You asked for it: it is in the world file.\n");
            if (sys) std::printf("  It is part of @system.\n");
            if (!mine && !sys && u.empty()) std::printf("  Nothing needs it; --depclean would remove it.\n");
            // The shortest way from something that was asked for.
            if (!mine && !sys && !u.empty()) {
                std::unordered_map<const Pkg*, const Pkg*> via{{p, nullptr}};
                std::deque<const Pkg*> todo{p};
                const Pkg* top = nullptr;
                while (!todo.empty() && !top) {
                    const Pkg* q = todo.front();
                    todo.pop_front();
                    for (auto& e : users[q])
                        if (via.emplace(e.from, q).second) {
                            if (in(*e.from, wanted) || in(*e.from, system)) {
                                top = e.from;
                                break;
                            }
                            todo.push_back(e.from);
                        }
                }
                if (top) {
                    std::string way = in(*top, wanted) ? "you" : "@system";
                    for (const Pkg* q = top; q; q = via[q]) way += " > " + (q == p ? std::string(p->pn()) : std::string(q->cp));
                    std::printf("  It came with something: %s\n", way.c_str());
                } else {
                    std::printf("  Only packages that nothing needs hold it; --depclean would remove them all.\n");
                }
            }
            std::string when = field("BUILD_TIME"), size = field("SIZE");
            std::time_t t = std::strtoll(when.c_str(), nullptr, 10);
            char b[32] = "";
            std::tm tm;
            if (t && localtime_r(&t, &tm)) std::strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
            auto g = times.of(p->cp);
            std::printf("  Built %s%s, takes %s\n", *b ? b : "at an unknown time", g.runs ? (" in about " + duration(g.seconds)).c_str() : "", human(std::strtoull(size.c_str(), nullptr, 10)).c_str());
            if (!u.empty()) {
                std::printf("  Needed by:\n");
                std::map<std::pair<std::string, std::string>, std::set<std::string>> lines; // package and atom, what for
                for (auto& e : u) lines[{e.from->cpv(), e.atom->str()}].insert(kinds[e.cls]);
                size_t n = 0;
                for (auto& [k, v] : lines) {
                    if (++n > 25) {
                        std::printf("    ... and %zu more\n", lines.size() - 25);
                        break;
                    }
                    std::printf("    %-42s %s%s: %s%s\n", k.first.c_str(), dim, join({v.begin(), v.end()}, ", ").c_str(), k.second.c_str(), off);
                }
            }
            if (p->flags.empty()) continue;
            Pkg* now = nullptr; // the settings are about ebuilds
            for (Pkg* q : tree.ebuilds(p->cp))
                if (q->ver == p->ver && (!now || c.repo_name(*q) == sv(field("repository")))) now = q;
            if (now) c.compute_flags(*now);
            std::printf("  Flags:\n");
            for (auto& f : p->flags) {
                const Flag* n = now ? now->flag(f.name) : nullptr;
                std::string why = n ? c.flag_reason(*now, f.name) : now ? "the ebuild does not have it any more" : "the ebuild is gone";
                if (n && n->on != f.on) why = std::string("built this way; today it would be ") + (n->on ? "on" : "off") + ", from " + why;
                std::printf("    %s%s%-26s%s %s%s%s\n", f.on ? green : red, f.on ? "+" : "-", std::string(f.name).c_str(), off, dim, why.c_str(), off);
            }
        }
    }
    return bad;
}
} // namespace rp
