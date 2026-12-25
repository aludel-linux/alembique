#pragma once
#include "util.hpp"

#include <map>

namespace rp {
// Just enough JSON for the few files Portage keeps in it.
struct Json {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    std::string text; // String: the value; Number, Bool: as written
    std::vector<Json> items;
    std::map<std::string, Json> members;

    static Json str(std::string s);
    static Json array(std::vector<Json> v);
    static std::optional<Json> parse(sv s);
    std::string dump() const;
};
} // namespace rp
