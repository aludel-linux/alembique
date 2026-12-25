#pragma once
#include "atom.hpp"

namespace rp {
// A dependency string as a flat tree: a group's children follow it, up to `end`.
struct DepNode {
    enum Kind : uint8_t { Leaf, All, AnyOf, ExactlyOne, AtMostOne, IfUse, IfNotUse };
    Kind kind = Leaf;
    uint32_t end = 0;  // index one past the last descendant
    int32_t atom = -1; // Leaf: index into Dep::atoms
    std::string text;  // flag of a conditional; the word of a non-atom leaf
};
struct Dep {
    std::vector<DepNode> nodes; // nodes[0] is the root All group
    std::vector<Atom> atoms;
    bool ok = true;
    bool empty() const { return nodes.size() <= 1; }
};
Dep parse_dep(sv s);        // DEPEND and friends
Dep parse_words(sv s);      // LICENSE, REQUIRED_USE: leaves stay words

template <class F> void children(const Dep& d, uint32_t group, F&& f) {
    for (uint32_t i = group + 1; i < d.nodes[group].end;) {
        f(i);
        i = d.nodes[i].kind == DepNode::Leaf ? i + 1 : d.nodes[i].end;
    }
}
} // namespace rp
