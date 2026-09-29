// CHECKs the MySQL family refuses at CREATE TABLE, refused by validate().
//
// Both servers refuse a CHECK that names an AUTO_INCREMENT column (MySQL 3818,
// MariaDB 1901) or a column a foreign key's referential action writes to
// (MySQL 3823, MariaDB 1901), and say so only once the statement runs. Which
// actions count was tried on MySQL 8.4 and MariaDB 12.3, which agree: ON
// UPDATE CASCADE, SET NULL and SET DEFAULT on either event, and not ON DELETE
// CASCADE, which deletes the row rather than writing to it.

#include "harness.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/model/entity.h>

using namespace schemata;

namespace {

struct CkParent {
    std::int64_t id{};
};

struct CkAutoColumn {
    std::int64_t id{};
};

struct CkAutoTable {
    std::int64_t id{};
    std::int64_t x{};
};

struct CkSetNull {
    std::int64_t                id{};
    std::optional<std::int64_t> parent_id;
};

struct CkUpdateCascade {
    std::int64_t id{};
    std::int64_t parent_id{};
};

struct CkDeleteCascade {
    std::int64_t id{};
    std::int64_t parent_id{};
};

struct CkOtherColumn {
    std::int64_t                id{};
    std::optional<std::int64_t> parent_id;
    std::int64_t                x{};
    std::string                 note;
};

} // namespace

template <>
struct schemata::Entity<CkParent> {
    static void describe(EntityBuilder<CkParent>& e) {
        e.table("ck_parent");
        SCH_KEY(e, id);
    }
};

template <>
struct schemata::Entity<CkAutoColumn> {
    static void describe(EntityBuilder<CkAutoColumn>& e) {
        e.table("ck_auto_column");
        SCH_KEY(e, id).identity().check("id > 0");
    }
};

template <>
struct schemata::Entity<CkAutoTable> {
    static void describe(EntityBuilder<CkAutoTable>& e) {
        e.table("ck_auto_table");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, x);
        e.check("CK_ck_auto_table_x", "x > 0 AND `ID` < 1000");
    }
};

template <>
struct schemata::Entity<CkSetNull> {
    static void describe(EntityBuilder<CkSetNull>& e) {
        e.table("ck_set_null");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id).check("parent_id > 0");
        e.references({"parent_id"}, "", "ck_parent", {"id"})
            .on_delete(ReferentialAction::set_null);
    }
};

template <>
struct schemata::Entity<CkUpdateCascade> {
    static void describe(EntityBuilder<CkUpdateCascade>& e) {
        e.table("ck_update_cascade");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        e.references({"parent_id"}, "", "ck_parent", {"id"})
            .on_update(ReferentialAction::cascade);
        e.check("CK_ck_update_cascade_parent", "ck_update_cascade.parent_id <> 7");
    }
};

template <>
struct schemata::Entity<CkDeleteCascade> {
    static void describe(EntityBuilder<CkDeleteCascade>& e) {
        e.table("ck_delete_cascade");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id).check("parent_id > 0");
        e.references({"parent_id"}, "", "ck_parent", {"id"})
            .on_delete(ReferentialAction::cascade)
            .on_update(ReferentialAction::restrict_);
    }
};

// The column a SET NULL writes is only in a literal and a function's name
// here, and the CHECKs name other columns.
template <>
struct schemata::Entity<CkOtherColumn> {
    static void describe(EntityBuilder<CkOtherColumn>& e) {
        e.table("ck_other_column");
        SCH_KEY(e, id);
        SCH_PROP(e, parent_id);
        SCH_PROP(e, x).check("x > 0");
        SCH_PROP(e, note).max_length(20);
        e.check("CK_ck_other_column_note", "note <> 'parent_id' AND parent_id(x) IS NULL");
        e.references({"parent_id"}, "", "ck_parent", {"id"})
            .on_delete(ReferentialAction::set_null);
    }
};

namespace {

template <typename T>
std::vector<std::string> problems(Dialect dialect) {
    Model m;
    m.add<CkParent>();
    m.add<T>();
    return m.validate(dialect);
}

bool mentions(const std::vector<std::string>& problems, std::string_view text) {
    return std::any_of(problems.begin(), problems.end(), [&](const std::string& p) {
        return p.find(text) != std::string::npos;
    });
}

} // namespace

TEST(core, a_check_naming_an_auto_increment_column_is_refused_on_the_servers) {
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        const auto column = problems<CkAutoColumn>(dialect);
        CHECK_EQ(column.size(), std::size_t{1});
        CHECK(mentions(column, "3818"));
        CHECK(mentions(column, "ck_auto_column.id"));

        // Found inside a conjunction, quoted and in another case, and named
        // as the model declares it.
        const auto table = problems<CkAutoTable>(dialect);
        CHECK_EQ(table.size(), std::size_t{1});
        CHECK(mentions(table, "CK_ck_auto_table_x"));
        CHECK(mentions(table, "names 'id'"));
    }
    CHECK(problems<CkAutoColumn>(Dialect::sqlite).empty());
    CHECK(problems<CkAutoTable>(Dialect::sqlite).empty());
}

TEST(core, a_check_naming_a_column_a_key_action_writes_is_refused_on_the_servers) {
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        const auto set_null = problems<CkSetNull>(dialect);
        CHECK_EQ(set_null.size(), std::size_t{1});
        CHECK(mentions(set_null, "3823"));
        CHECK(mentions(set_null, "ON DELETE SET NULL"));

        // Qualified with the table's name, which is still the column.
        const auto cascade = problems<CkUpdateCascade>(dialect);
        CHECK_EQ(cascade.size(), std::size_t{1});
        CHECK(mentions(cascade, "ON UPDATE CASCADE"));
    }
    CHECK(problems<CkSetNull>(Dialect::sqlite).empty());
    CHECK(problems<CkUpdateCascade>(Dialect::sqlite).empty());
}

TEST(core, a_check_the_servers_accept_beside_a_key_action_is_left_alone) {
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb, Dialect::sqlite}) {
        CHECK(problems<CkDeleteCascade>(dialect).empty());
        CHECK(problems<CkOtherColumn>(dialect).empty());
    }
}
