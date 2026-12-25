// One program under several names: "alembique", or "alm" for short, is the package manager, "alm-look" the same but unable to
// change anything, and ebuilds find their helpers (dobin, doins, ...) as links to it.
#include "aur.hpp"
#include "commands.hpp"
#include "extras.hpp"
#include "declare.hpp"
#include "gitpkg.hpp"
#include "kernels.hpp"
#include "sys.hpp"

#include <algorithm>
#include <cstdio>

int main(int argc, char** argv) {
    using namespace rp;
    std::string name = base_name(argv[0]);
    std::vector<std::string> args(argv + 1, argv + argc);
    auto& helpers = helper_names();
    if (std::find(helpers.begin(), helpers.end(), name) != helpers.end()) return helper(name, std::move(args));
    try {
        std::string first = args.empty() ? "" : args[0];
        auto rest = [&] { return std::vector<std::string>(args.begin() + 1, args.end()); };
        if (first == "@ver") return version_command(rest());
        if (first == "@query") return query_command(rest());
        if (first == "portageq") return portageq_command(rest());
        if (name == "portageq") return portageq_command(args);
        if (name == "dispatch-conf") return dispatch_command(args);
        if (name == "ebuild") return ebuild_command(args);
        if (name == "env-update" || name == "quickpkg" || name == "fixpackages") {
            std::erase(args, "--no-ldconfig"); // the cache of the linker is only written when it has to be
            args.insert(args.begin(), "--" + name);
            return emerge_command(args, false);
        }
        if (name == "emerge-webrsync") return webrsync_command(args);
        if (first == "webrsync" && name != "alm-look") return webrsync_command(rest());
        if (first == "system" && name != "alm-look") return system_command(rest());
        if (first == "aur") return aur_command(rest());
        if (first == "git" && name != "alm-look") return git_command(rest());
        if (first == "why") {
            args[0] = "--explain";
            return emerge_command(args, false);
        }
        if (first == "try" && name != "alm-look") return try_command(rest());
        if (first == "snapshots" && name != "alm-look") return snapshot_command(rest());
        if (first == "kernel" && name != "alm-look") return kernel_command(rest());
        if (first == "news") return news_command(rest());
        if (first == "dispatch-conf" && name != "alm-look") return dispatch_command(rest());
        if (first == "ebuild" && name != "alm-look") return ebuild_command(rest());
        return emerge_command(args, name == "alm-look");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s: %s\n", name.c_str(), e.what());
        return 2;
    }
}
