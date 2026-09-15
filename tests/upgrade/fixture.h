#pragma once

// The upgrade fixture: one model, its migrations, and the rows put into it.
//
// Compiled twice -- by the writer against an older Schemata, and by
// sch_tests_upgrade against this one -- so it uses only what every baseline
// has. Everything a database carries from one release to the next should
// appear here at least once, because each generated name, trigger text,
// column rendering and history row is something an older library may have
// written differently from how this one would.

#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/context/context.h>
#include <schemata/core/types.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/model/model.h>
#include <schemata/schema/migrate.h>

namespace sch_upgrade {

struct Region {
    std::int64_t id = 0;
    std::string  name;  // VARCHAR(40), unique()
};

struct Owner {
    std::int64_t                id = 0;
    std::string                 email;       // VARCHAR(190), unique()
    std::string                 handle;      // VARCHAR(32), a collation alias
    std::string                 status;      // one_of(), with a default
    schemata::Blob              token;       // BINARY(16), not indexed
    std::optional<std::int64_t> sponsor_id;  // a self-reference, SET NULL
    std::optional<std::int64_t> region_id;   // onto a mixed-case table, SET NULL
    schemata::timestamp         created_at;  // DATETIME(0)
    schemata::timestamp         updated_at;  // on_update_now()
};

struct Entry {
    std::int64_t               id       = 0;
    std::int64_t               owner_id = 0;    // indexed(), CASCADE
    double                     amount   = 0.0;  // DECIMAL(12,4)
    std::string                digest;          // CHAR(64), a named unique index
    std::string                body;            // LONGTEXT
    std::optional<std::string> note;            // TEXT, nullable
    schemata::Blob             payload;         // BLOB
    schemata::Blob             ip;              // VARBINARY(16)
    bool                       flagged  = false;  // a default
    std::int32_t               priority = 0;      // in a named composite index
};

} // namespace sch_upgrade

template <>
struct schemata::Entity<sch_upgrade::Region> {
    static void describe(schemata::EntityBuilder<sch_upgrade::Region>& e) {
        // Mixed case on purpose. A server that folds table names reports a
        // foreign key onto this table with the name lower-cased.
        e.table("UpgradeRegion");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, name).max_length(40).unique();
    }
};

template <>
struct schemata::Entity<sch_upgrade::Owner> {
    static void describe(schemata::EntityBuilder<sch_upgrade::Owner>& e) {
        e.table("upgrade_owners");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, email).max_length(190).unique();
        SCH_PROP(e, handle).max_length(32).collation("ci");
        // A value holding a parenthesis: SQLite's CHECK text has to read back whole.
        SCH_PROP(e, status)
            .max_length(16)
            .one_of({"active", "held (review)", "suspended"})
            .default_sql("'active'");
        SCH_PROP(e, token).max_length(16).fixed_length();
        SCH_PROP(e, sponsor_id).indexed();
        SCH_PROP(e, region_id).indexed();
        SCH_PROP(e, created_at).precision(0);
        SCH_PROP(e, updated_at).on_update_now();
        e.belongs_to<sch_upgrade::Owner>(&sch_upgrade::Owner::sponsor_id)
            .on_delete(schemata::ReferentialAction::set_null);
        e.belongs_to<sch_upgrade::Region>(&sch_upgrade::Owner::region_id)
            .on_delete(schemata::ReferentialAction::set_null);
    }
};

template <>
struct schemata::Entity<sch_upgrade::Entry> {
    static void describe(schemata::EntityBuilder<sch_upgrade::Entry>& e) {
        e.table("upgrade_entries");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, owner_id).indexed();
        SCH_PROP(e, amount).decimal(12, 4);
        SCH_PROP(e, digest).max_length(64).fixed_length();
        SCH_PROP(e, body).max_length(schemata::max_declarable_length);
        SCH_PROP(e, note);
        SCH_PROP(e, payload);
        SCH_PROP(e, ip).max_length(16);
        SCH_PROP(e, flagged).default_sql("0");
        SCH_PROP(e, priority);
        e.index({"owner_id", "priority"}, false, "upgrade_entries_owner_priority");
        e.index({"digest"}, true, "upgrade_entries_digest");
        e.belongs_to<sch_upgrade::Owner>(&sch_upgrade::Entry::owner_id)
            .on_delete(schemata::ReferentialAction::cascade);
    }
};

namespace sch_upgrade {

inline const schemata::Model& model() {
    static const schemata::Model m = [] {
        schemata::Model built;
        built.add<Region>().add<Owner>().add<Entry>();
        built.collation("ci", schemata::Dialect::mysql, "utf8mb4_0900_ai_ci")
            .collation("ci", schemata::Dialect::mariadb, "utf8mb4_general_ci")
            .collation("ci", schemata::Dialect::sqlite, "NOCASE");
        return built;
    }();
    return m;
}

/// Data migrations only. One that created or indexed something would be drift
/// against the model on every engine and prove nothing about upgrades.
inline std::vector<schemata::Migration> migrations() {
    return {
        {"0001_flag_large_entries",
         "Flag every entry over 100",
         {"UPDATE upgrade_entries SET flagged = 1 WHERE amount > 100"}},
        {"0002_push_back_silent_entries",
         "Move entries without a note down the list",
         {"UPDATE upgrade_entries SET priority = priority + 10 WHERE note IS NULL"}},
    };
}

inline schemata::Blob bytes(std::initializer_list<int> values) {
    schemata::Blob out;
    for (const int v : values) {
        out.push_back(static_cast<std::byte>(v));
    }
    return out;
}

inline schemata::Blob counting(int first, int count) {
    schemata::Blob out;
    for (int i = 0; i < count; ++i) {
        out.push_back(static_cast<std::byte>(first + i));
    }
    return out;
}

inline schemata::timestamp at(int year, unsigned month, unsigned day, int hour, int minute,
                              int second, int micros) {
    using namespace std::chrono;
    return sys_days{std::chrono::year{year} / month / day} + hours{hour} + minutes{minute} +
           seconds{second} + microseconds{micros};
}

/// The regions as written, in name order.
inline std::vector<Region> regions() {
    std::vector<Region> out(2);
    out[0].name = "North";
    out[1].name = "South";
    return out;
}

/// The owners as written, in email order. Keys, sponsors and regions are
/// filled in by `seed()` once the database has handed the keys out.
inline std::vector<Owner> owners() {
    std::vector<Owner> out(3);
    out[0].email      = "ada@example.com";
    out[0].handle     = "Ada";
    out[0].status     = "active";
    out[0].token      = counting(0x00, 16);
    out[0].created_at = at(2026, 1, 2, 3, 4, 5, 0);
    out[0].updated_at = at(2026, 3, 4, 5, 6, 7, 123456);

    out[1].email      = "grace@example.com";
    out[1].handle     = "Grace";
    out[1].status     = "held (review)";
    out[1].token      = counting(0xF0, 16);
    out[1].created_at = at(2026, 1, 3, 4, 5, 6, 0);
    out[1].updated_at = at(2026, 3, 5, 6, 7, 8, 654321);

    out[2].email      = "linus@example.com";
    out[2].handle     = "Linus";
    out[2].status     = "suspended";
    out[2].token      = counting(0x70, 16);
    out[2].created_at = at(2026, 1, 4, 5, 6, 7, 0);
    out[2].updated_at = at(2026, 3, 6, 7, 8, 9, 1);
    return out;
}

/// Who sponsored whom, by email.
inline std::optional<std::string> sponsor_of(std::string_view email) {
    if (email == "ada@example.com") {
        return std::nullopt;
    }
    return std::string("ada@example.com");
}

/// Where each owner is, by region name.
inline std::optional<std::string> region_of(std::string_view email) {
    if (email == "ada@example.com") {
        return std::string("North");
    }
    if (email == "grace@example.com") {
        return std::string("South");
    }
    return std::nullopt;
}

/// The entries as written, in digest order. `owner_of()` says whose each is.
inline std::vector<Entry> entries() {
    std::vector<Entry> out(4);
    out[0].amount   = 12.5;
    out[0].digest   = std::string(64, 'a');
    out[0].body     = "short";
    out[0].note     = "first";
    out[0].payload  = bytes({0x00, 0x01, 0x02});
    out[0].ip       = bytes({127, 0, 0, 1});
    out[0].priority = 1;

    out[1].amount   = 150.25;
    out[1].digest   = std::string(64, 'b');
    out[1].body     = std::string(70000, 'x') + "end";  // past what TEXT holds
    out[1].payload  = bytes({0xFF, 0x00, 0xFF});
    out[1].ip       = counting(0x20, 16);
    out[1].priority = 2;

    out[2].amount   = 7.0625;
    out[2].digest   = std::string(64, 'c');
    out[2].body     = "grace's";
    out[2].payload  = bytes({0x42});
    out[2].ip       = bytes({10, 1, 2, 3});
    out[2].priority = 3;

    out[3].amount   = 100.0;  // on the boundary, so not flagged
    out[3].digest   = std::string(64, 'd');
    out[3].body     = "linus's";
    out[3].note     = "boundary";
    out[3].payload  = bytes({0x7E, 0x7F});
    out[3].ip       = bytes({192, 168, 0, 1});
    out[3].priority = 4;
    return out;
}

inline std::string owner_of(const Entry& entry) {
    if (entry.digest[0] == 'a' || entry.digest[0] == 'b') {
        return "ada@example.com";
    }
    return entry.digest[0] == 'c' ? "grace@example.com" : "linus@example.com";
}

/// The entries once `migrations()` have run over them.
inline std::vector<Entry> migrated_entries() {
    auto out = entries();
    for (auto& entry : out) {
        entry.flagged = entry.amount > 100;
        if (!entry.note) {
            entry.priority += 10;
        }
    }
    return out;
}

/// Put the rows in through the library's own write path, so what is stored is
/// what that version of the library stores.
inline void seed(schemata::driver::Connection& db) {
    // Declared before the Context: a tracked entity has to outlive it.
    auto places = regions();
    auto people = owners();
    auto rows   = entries();

    schemata::Context ctx(db, model());

    for (auto& place : places) {
        ctx.add(place);
    }
    ctx.save_changes();

    // The sponsor first, so the others are inserted with their sponsor set.
    // Setting it afterwards would be an UPDATE, and on_update_now would move
    // updated_at away from the value the check expects.
    for (std::size_t i = 0; i < people.size(); ++i) {
        for (const auto& place : places) {
            if (region_of(people[i].email) == place.name) {
                people[i].region_id = place.id;
            }
        }
        if (i > 0) {
            people[i].sponsor_id = people[0].id;
        }
        ctx.add(people[i]);
        if (i == 0) {
            ctx.save_changes();
        }
    }
    ctx.save_changes();

    for (auto& row : rows) {
        for (const auto& person : people) {
            if (person.email == owner_of(row)) {
                row.owner_id = person.id;
            }
        }
        ctx.add(row);
    }
    ctx.save_changes();
}

} // namespace sch_upgrade
