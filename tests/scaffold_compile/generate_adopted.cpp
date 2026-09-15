// Scaffolds a model from a database another application wrote.
//
// Run while the tests build, like `generate.cpp` beside it, so what
// `adopted_check.cpp` compiles and runs is exactly what the scaffolder emits
// today rather than a copy of what it emitted once.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>

#include <schemata/scaffold/emit.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sqlite.h>

#include "adopted_schema.h"

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: sch_scaffold_adopt <output-directory>\n");
        return 2;
    }

    try {
        // In memory: the database is the DDL, and nothing here needs a file.
        auto db = schemata::sqlite(":memory:");
        sch_test::adopted::create(*db);

        const auto snapshot = schemata::read_schema(*db);

        schemata::scaffold::Options options;
        options.name_space = "adopted";
        options.context    = "Adopted";

        const auto                  files = schemata::scaffold::emit(snapshot, options);
        const std::filesystem::path out(argv[1]);
        std::filesystem::create_directories(out);

        for (const auto& file : files) {
            std::ofstream stream(out / file.path, std::ios::binary | std::ios::trunc);
            if (!stream) {
                std::fprintf(stderr, "sch_scaffold_adopt: could not write %s\n",
                             (out / file.path).string().c_str());
                return 1;
            }
            stream << file.content;
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "sch_scaffold_adopt: %s\n", e.what());
        return 1;
    }
    return 0;
}
