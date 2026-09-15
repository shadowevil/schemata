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

/// Say what this schema's collations mean on the other two engines.
///
/// The scaffolder declared each one for MariaDB, where it read them, and left
/// the rest commented out -- deliberately, because whether one engine's
/// collation matches another's depends on what is in the column, and that is
/// a claim about this data rather than about the engines. This function is
/// where it gets made, by hand, with the reasoning written down. It is not in
/// the generated headers because re-scaffolding would overwrite it.
///
/// Seven columns across 114 tables ask for anything at all. Every other text
/// column simply takes its table's default and is left alone.
void declare_collations(schemata::Model& model) {
    // Six JSON documents and one audit detail, pinned to a binary collation
    // so that nothing about them is folded: two keys differing only in case
    // are two different keys, and an audit line is evidence rather than
    // prose. SQLite's BINARY compares byte for byte, which is the same
    // promise.
    model.collation("utf8mb4_bin", schemata::Dialect::mysql, "utf8mb4_bin")
        .collation("utf8mb4_bin", schemata::Dialect::sqlite, "BINARY");

    // `player_coins.account_name` is the primary key, and it was pinned to
    // this collation rather than its table's so that it matches the accounts
    // table it is looked up against. What is being claimed on SQLite's behalf
    // is narrower than it looks: NOCASE folds the 26 ASCII letters and
    // nothing else, so this is only true while account names stay ASCII. They
    // do here -- registration refuses anything else -- and if that ever
    // changed, this line is the one that would have to change with it.
    model.collation("utf8mb4_0900_ai_ci", schemata::Dialect::mysql, "utf8mb4_0900_ai_ci")
        .collation("utf8mb4_0900_ai_ci", schemata::Dialect::sqlite, "NOCASE");
}

std::vector<Named> every_model() {
    std::vector<Named> models;
    models.push_back({"accounts", make_accountsschema_model()});
    models.push_back({"admin_dashboard", make_admin_dashboardschema_model()});
    models.push_back({"characters", make_charactersschema_model()});
    models.push_back({"commerce", make_commerceschema_model()});
    models.push_back({"logistics", make_logisticsschema_model()});
    models.push_back({"world", make_worldschema_model()});

    for (auto& named : models) {
        declare_collations(named.model);
    }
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
        // A model this engine cannot take is reported rather than fatal, and
        // the guard stays even though all six now pass it. It is what caught
        // the two places the source schema said something SQLite or MySQL
        // cannot -- six index names shared across tables, and a default on a
        // TEXT column -- before a single statement ran. See Portability in
        // the README for what each cost to fix. A regeneration that loses
        // those edits lands here again rather than halfway through the DDL.
        const auto problems = model.validate(db->dialect());
        if (!problems.empty()) {
            std::printf("  %-16s not portable here: %zu problem(s)\n", name,
                        problems.size());
            ++bad;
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

    // Counted. A model one engine cannot take would be a fact about a schema
    // rather than a defect in it, but all six are clean on all three dialects
    // as committed, so anything printed here is a regression or a lost
    // portability edit -- and CI runs this, where only the exit status is
    // read. It used to be reported and not counted, which let a regeneration
    // that dropped both edits pass.
    int bad = validate_everywhere(models);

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
