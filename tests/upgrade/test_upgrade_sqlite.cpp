#include "upgrade_checks.h"
#include "upgrade_evolution.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <system_error>

#include <schemata/sqlite.h>

namespace {

/// A database file and the two WAL files beside it, removed however the
/// test ends.
struct ScratchFile {
    std::filesystem::path path;

    explicit ScratchFile(std::string_view baseline)
        : path(std::filesystem::temp_directory_path() /
               std::format("schemata_upgrade_{}_{}.db", baseline,
                           std::chrono::steady_clock::now().time_since_epoch().count())) {
        remove();
    }
    ~ScratchFile() { remove(); }

    void remove() const {
        std::error_code ignored;
        for (const char* suffix : {"", "-wal", "-shm"}) {
            std::filesystem::remove(path.string() + suffix, ignored);
        }
    }
};

} // namespace

TEST(upgrade_sqlite, a_database_from_every_baseline_is_taken_over) {
    for (const auto& baseline : sch_upgrade::baselines()) {
        const ScratchFile file(baseline);
        sch_upgrade::lay_down("sqlite", baseline, file.path.string());
        sch_upgrade::take_over(baseline, [&] { return schemata::sqlite(file.path.string()); });
    }
}

TEST(upgrade_sqlite, a_changed_model_is_applied_to_every_baseline) {
    for (const auto& baseline : sch_upgrade::baselines()) {
        const ScratchFile file(baseline);
        sch_upgrade::lay_down("sqlite", baseline, file.path.string());
        sch_upgrade::evolve(baseline, [&] { return schemata::sqlite(file.path.string()); });
    }
}
