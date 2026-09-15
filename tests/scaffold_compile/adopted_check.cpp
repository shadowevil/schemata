// Adoption, end to end: someone else's database, scaffolded, then used.
//
// The scaffold suite checks the text the emitter writes and the sqlite suite
// checks the pieces separately. Neither could catch the thing that made
// adoption fail in practice, which is that the three steps have to agree: the
// model has to validate, it has to describe the database it was read from
// without a word of drift, and the entities have to read the rows that are
// already there. Mapped by SQLite's affinities, all three held individually
// and the last one returned 2019 for '2019-03-18 14:45:10'.
//
// The headers included here were scaffolded while this project built, by
// `generate_adopted.cpp`, from the schema in `adopted_schema.h`.

#include "../harness.h"

#include <chrono>
#include <string>

#include <schemata/query/query.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/snapshot.h>
#include <schemata/sqlite.h>

#include "adopted_schema.h"

#include "Adopted.h"

TEST(sqlite, a_database_another_application_wrote_is_scaffolded_and_read_back) {
    auto db = schemata::sqlite(":memory:");
    sch_test::adopted::create(*db);
    sch_test::adopted::fill(*db);

    // 1. The scaffolded model is one Schemata itself accepts.
    const schemata::Model model = make_adopted_model();
    if (const auto problems = model.validate(schemata::Dialect::sqlite); !problems.empty()) {
        std::string said = "the scaffolded model does not validate:";
        for (const auto& problem : problems) {
            said += "\n          " + problem;
        }
        ::sch_test::fail(__FILE__, __LINE__, said);
    }

    // 2. And it describes the database it was read from, exactly. A mapping
    //    that reads values correctly but drifts is not an adoption: the first
    //    ensure_schema() would propose rebuilding the table it came from.
    if (const auto drift = schemata::verify_schema(*db, model); !drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         "the scaffolded model drifts from the database it was read from:\n" +
                             drift.report());
    }

    // 3. Every stored value reads back as the value that is stored.
    const auto rows = schemata::from<adopted::Customer>(*db, model).to_vector();
    CHECK_EQ(rows.size(), std::size_t{1});
    if (rows.empty()) {
        return;
    }
    const auto& row = rows.front();

    CHECK_EQ(row.name, std::string("Ada"));

    // The untyped column, mapped as text because text is the only C++ type
    // that holds everything SQLite will put in one.
    CHECK(row.nickname.has_value());
    if (row.nickname) {
        CHECK_EQ(*row.nickname, std::string("countess"));
    }

    // The one this whole exercise is about: a DATETIME is a moment, not the
    // number 2019.
    using namespace std::chrono;
    const schemata::timestamp created =
        sys_days{year{2019} / March / 18} + hours{14} + minutes{45} + seconds{10};
    CHECK(row.created_at == created);

    CHECK(row.birthday.has_value());
    if (row.birthday) {
        CHECK(*row.birthday == schemata::date{year{1815} / December / 10});
    }

    CHECK(row.seen_at.has_value());
    if (row.seen_at) {
        CHECK(*row.seen_at == schemata::timestamp{sys_days{year{2021} / July / 4} + hours{8}});
    }

    CHECK(row.is_active);
    CHECK_EQ(row.balance, 1234.56);
    CHECK(row.rating.has_value());
    if (row.rating) {
        CHECK_EQ(*row.rating, 4.5);
    }
    CHECK_EQ(row.status, std::string("active"));

    // 4. And a new entity starts where the database's own defaults start, so
    //    a row inserted through it is the row the other application's INSERT
    //    would have made.
    const adopted::Customer fresh{};
    CHECK(fresh.is_active);
    CHECK_EQ(fresh.status, std::string("new"));
}
