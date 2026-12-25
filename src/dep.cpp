#include "dep.hpp"

namespace rp {
static Dep parse(sv s, bool atoms) {
    Dep d;
    d.nodes.push_back({DepNode::All, 0, -1, {}});
    std::vector<uint32_t> open{0};
    std::optional<DepNode> pending;
    each_word(s, [&](sv w) {
        if (!d.ok) return;
        if (w == "(") {
            DepNode n = pending ? std::move(*pending) : DepNode{DepNode::All, 0, -1, {}};
            pending.reset();
            open.push_back(d.nodes.size());
            d.nodes.push_back(std::move(n));
            return;
        }
        if (pending) {
            d.ok = false;
            return;
        }
        if (w == ")") {
            if (open.size() < 2) {
                d.ok = false;
                return;
            }
            d.nodes[open.back()].end = d.nodes.size();
            open.pop_back();
        } else if (w == "||") {
            pending = DepNode{DepNode::AnyOf, 0, -1, {}};
        } else if (w == "^^") {
            pending = DepNode{DepNode::ExactlyOne, 0, -1, {}};
        } else if (w == "??") {
            pending = DepNode{DepNode::AtMostOne, 0, -1, {}};
        } else if (w.back() == '?') {
            bool n = w[0] == '!';
            w.remove_suffix(1);
            if (n) w.remove_prefix(1);
            pending = DepNode{n ? DepNode::IfNotUse : DepNode::IfUse, 0, -1, std::string(w)};
        } else if (atoms) {
            auto a = parse_atom(w);
            if (!a) {
                d.ok = false;
                return;
            }
            d.nodes.push_back({DepNode::Leaf, 0, int32_t(d.atoms.size()), {}});
            d.atoms.push_back(std::move(*a));
        } else {
            d.nodes.push_back({DepNode::Leaf, 0, -1, std::string(w)});
        }
    });
    if (pending || open.size() != 1) d.ok = false;
    d.nodes[0].end = d.nodes.size();
    return d;
}
Dep parse_dep(sv s) { return parse(s, true); }
Dep parse_words(sv s) { return parse(s, false); }
} // namespace rp
