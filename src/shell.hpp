#pragma once
#include "util.hpp"

namespace rp {
// Walks through bash text without running it. Quotes, expansions, parentheses, comments and here-documents
// count as one step each, so that what is left between them is the plain structure of the script.
struct ShellScan {
    sv t;
    size_t i = 0;
    bool start = true; // at the beginning of a word
    struct Here {
        std::string end;
        bool dash = false, quoted = false;
    };
    std::vector<Here> here; // announced on this line, their text follows it
    explicit ShellScan(sv text, size_t from = 0) : t(text), i(from) {}
    bool done() const { return i >= t.size(); }
    void step();
};
struct ShellItem {
    enum Kind { Assign, Function, Other } kind;
    std::string name, text; // Function: the text between the braces
};
// The top level of a script.
std::vector<ShellItem> shell_items(sv text);
// Is "$name", "${name...}" and the like in there?
bool shell_uses(sv text, sv name);
// Every name that is expanded somewhere.
std::vector<std::string> shell_names(sv text);
} // namespace rp
