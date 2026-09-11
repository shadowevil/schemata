// schemata scaffold -- reverse-engineers C++ entities from a live database.
//
// Placeholder. The emitter is phase 10 of the core plan and depends on the
// schema reader from each engine plan; there is nothing to generate until
// those land.

#include <cstdio>
#include <string>
#include <string_view>

#include <schemata/core/version.h>

int main(int argc, char** argv) {
    const std::string version{schemata::version()};

    if (argc > 1 && std::string_view{argv[1]} == "--version") {
        std::printf("%s\n", version.c_str());
        return 0;
    }

    std::printf("schemata %s\n\n", version.c_str());
    std::printf("usage: schemata scaffold --from <connection> --out <dir>\n\n");
    std::printf("Not yet implemented. See docs/plans/00-CORE.md phase 10.\n");
    return 0;
}
