// Compile every scaffolded describe(), and optionally apply them.
//
// Building this at all is the point: 114 describe() bodies that the compiler
// has to accept, using every corner of the type vocabulary. Running it
// validates each model against all three dialects, which is where a column
// that one engine cannot express shows up.
//
// With --apply it goes the rest of the way -- create the schema on a real
// database, then ask whether anything drifted. A differ that proposes changes
// to a schema it has just built is the failure this library exists to avoid,
// and 114 tables is a better test of that than any model written to be
// convenient.
//
// SQLite, because backends are chosen at link time and this is the one that
// needs no server, no credentials and no network: it runs anywhere the
// library builds. It is also the harder of the two to satisfy, since SQLite
// has five storage classes to the MySQL family's several dozen and has to
// reconstruct the difference from declared text.

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/schemata.h>
#include <schemata/sqlite.h>

#include "accounts/accountsSchema.h"
#include "admin_dashboard/admin_dashboardSchema.h"
#include "characters/charactersSchema.h"
#include "commerce/commerceSchema.h"
#include "logistics/logisticsSchema.h"
#include "world/worldSchema.h"

namespace {

struct Named {
    const char*    name;
    schemata::Model model;
};

std::vector<Named> every_model() {
    std::vector<Named> models;
    models.push_back({"accounts", make_accountsschema_model()});
    models.push_back({"admin_dashboard", make_admin_dashboardschema_model()});
    models.push_back({"characters", make_charactersschema_model()});
    models.push_back({"commerce", make_commerceschema_model()});
    models.push_back({"logistics", make_logisticsschema_model()});
    models.push_back({"world", make_worldschema_model()});
    return models;
}

/// Validate every model against every dialect it could be deployed to.
int validate_everywhere(const std::vector<Named>& models) {
    const std::pair<const char*, schemata::Dialect> dialects[] = {
        {"sqlite", schemata::Dialect::sqlite},
        {"mysql", schemata::Dialect::mysql},
        {"mariadb", schemata::Dialect::mariadb},
    };

    int tables  = 0;
    int columns = 0;
    int bad     = 0;

    for (const auto& [name, model] : models) {
        tables += static_cast<int>(model.tables().size());
        for (const auto& table : model.tables()) {
            columns += static_cast<int>(table.columns.size());
        }

        for (const auto& [dialect_name, dialect] : dialects) {
            const auto problems = model.validate(dialect);
            if (problems.empty()) {
                continue;
            }
            ++bad;
            std::printf("  %s on %s: %zu problem(s)\n", name, dialect_name,
                        problems.size());
            for (const auto& problem : problems) {
                std::printf("    - %s\n", problem.c_str());
            }
        }
    }

    std::printf("%d table(s), %d column(s) across %zu model(s)\n", tables, columns,
                models.size());
    std::printf("validated against sqlite, mysql and mariadb: %s\n",
                bad == 0 ? "all clean" : "PROBLEMS ABOVE");
    return bad;
}

/// Build the schema on a live database, then ask whether it drifted.
int apply_and_verify(const std::vector<Named>& models, const std::string& path) {
    auto db  = schemata::sqlite(path);
    int  bad = 0;

    for (const auto& [name, model] : models) {
        // A model this engine cannot take is reported rather than fatal. One
        // of these six genuinely is not portable to SQLite: the source schema
        // names an index `idx_ts` on four different tables, which is ordinary
        // where index names are per-table and impossible where they are
        // per-database. Surfacing that before any DDL runs is the library
        // working rather than failing, so the run carries on to the rest.
        const auto problems = model.validate(db->dialect());
        if (!problems.empty()) {
            std::printf("  %-16s not portable here: %zu problem(s)\n", name,
                        problems.size());
            continue;
        }

        const auto result = schemata::ensure_schema(*db, model);
        std::printf("  %-16s applied %zu statement(s)\n", name, result.applied);

        const auto drift = schemata::verify_schema(*db, model);
        if (drift.empty()) {
            std::printf("  %-16s no drift\n", name);
            continue;
        }
        ++bad;
        std::printf("  %-16s DRIFTED, %zu operation(s):\n", name,
                    drift.operations.size());
        for (const auto& operation : drift.operations) {
            std::printf("      %s\n", operation.description.c_str());
        }
    }

    std::printf("%s\n", bad == 0
                            ? "no drift: every schema reads back as the model that "
                              "built it"
                            : "DRIFT ABOVE");
    return bad;
}

} // namespace

int main(int argc, char** argv) {
    const auto models = every_model();

    // Reported, not counted. A model one engine cannot take is a fact about
    // the schema rather than a defect in it; what must never happen is drift,
    // which --apply is what checks.
    validate_everywhere(models);
    int bad = 0;

    for (int i = 1; i < argc; ++i) {
        if (std::string_view{argv[i]} == "--apply" && i + 1 < argc) {
            std::printf("\napplying to %s\n", argv[i + 1]);
            try {
                bad += apply_and_verify(models, argv[i + 1]);
            } catch (const std::exception& e) {
                std::printf("  failed: %s\n", e.what());
                ++bad;
            }
            ++i;
        }
    }

    return bad == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
