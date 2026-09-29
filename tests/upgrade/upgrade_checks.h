#pragma once

// What this build must do with a database an older one built.
//
// Shared by the per-engine files. Each lays a baseline's fixture down with
// that baseline's writer, then hands take_over() a way to open the result.

#include "fixture.h"
#include "harness.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <schemata/context/context.h>
#include <schemata/query/query.h>
#include <schemata/schema/differ.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/migrate.h>

namespace sch_upgrade {

using OpenFn = std::function<std::unique_ptr<schemata::driver::Connection>()>;

/// The baseline commits this build was configured with, short hashes.
inline std::vector<std::string> baselines() {
    std::vector<std::string> out;
    std::string_view         list = SCH_UPGRADE_BASELINES;
    while (!list.empty()) {
        const auto comma = list.find(',');
        out.emplace_back(list.substr(0, comma));
        list = comma == std::string_view::npos ? std::string_view{} : list.substr(comma + 1);
    }
    return out;
}

/// The writer one baseline was built into, or a skip when not run by CTest.
inline std::string writer_for(std::string_view engine, std::string_view baseline) {
    const char* dir = std::getenv("SCHEMATA_UPGRADE_WRITER_DIR");
    if (dir == nullptr || *dir == '\0') {
        SKIP("SCHEMATA_UPGRADE_WRITER_DIR not set; run the upgrade tests through ctest");
    }
    std::filesystem::path path =
        std::filesystem::path(dir) / std::format("writer_{}_{}", engine, baseline);
#ifdef _WIN32
    path += ".exe";
#endif
    path.make_preferred();
    if (!std::filesystem::exists(path)) {
        ::sch_test::fail(__FILE__, __LINE__,
                         std::format("no writer for baseline {} at {}", baseline, path.string()));
    }
    return path.string();
}

/// Run a baseline's writer over one database.
inline void lay_down(std::string_view engine, std::string_view baseline, const std::string& target) {
    const int code = ::sch_test::run_program(writer_for(engine, baseline), {target});
    if (code != 0) {
        ::sch_test::fail(__FILE__, __LINE__,
                         std::format("the {} writer for baseline {} exited with {}", engine,
                                     baseline, code));
    }
}

inline std::vector<Region> load_regions(schemata::driver::Connection& db) {
    return schemata::from<Region>(db, model()).order_by(schemata::asc(&Region::name)).to_vector();
}

inline std::vector<Owner> load_owners(schemata::driver::Connection& db) {
    return schemata::from<Owner>(db, model()).order_by(schemata::asc(&Owner::email)).to_vector();
}

inline std::vector<Entry> load_entries(schemata::driver::Connection& db) {
    return schemata::from<Entry>(db, model()).order_by(schemata::asc(&Entry::digest)).to_vector();
}

/// The rows the baseline wrote, compared field by field.
inline void check_rows(schemata::driver::Connection& db, const std::string& at) {
    const auto expect = [&](bool ok, std::string_view what) {
        if (!ok) {
            ::sch_test::fail(__FILE__, __LINE__, at + std::string(what));
        }
    };

    const auto places = load_regions(db);
    expect(places.size() == regions().size(), "region count");
    std::map<std::int64_t, std::string> region_name;
    for (const auto& place : places) {
        region_name[place.id] = place.name;
    }

    const auto people = load_owners(db);
    const auto wanted = owners();
    expect(people.size() == wanted.size(), "owner count");

    std::map<std::int64_t, std::string> email_of;
    for (const auto& person : people) {
        email_of[person.id] = person.email;
    }
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const auto& got  = people[i];
        const auto& want = wanted[i];
        const auto  who  = std::format(" (owner {})", want.email);
        expect(got.email == want.email, "owner email" + who);
        expect(got.handle == want.handle, "owner handle" + who);
        expect(got.status == want.status, "owner status" + who);
        expect(got.token == want.token, "owner token" + who);
        expect(got.created_at == want.created_at, "owner created_at" + who);
        expect(got.updated_at == want.updated_at, "owner updated_at" + who);
        const std::optional<std::string> sponsor =
            got.sponsor_id ? std::optional<std::string>(email_of[*got.sponsor_id]) : std::nullopt;
        expect(sponsor == sponsor_of(want.email), "owner sponsor" + who);
        const std::optional<std::string> region =
            got.region_id ? std::optional<std::string>(region_name[*got.region_id]) : std::nullopt;
        expect(region == region_of(want.email), "owner region" + who);
    }

    const auto rows   = load_entries(db);
    const auto target = migrated_entries();
    expect(rows.size() == target.size(), "entry count");
    for (std::size_t i = 0; i < target.size(); ++i) {
        const auto& got  = rows[i];
        const auto& want = target[i];
        const auto  what = std::format(" (entry {})", want.digest.substr(0, 1));
        expect(email_of[got.owner_id] == owner_of(want), "entry owner" + what);
        expect(got.amount == want.amount, "entry amount" + what);
        expect(got.digest == want.digest, "entry digest" + what);
        expect(got.body == want.body, "entry body" + what);
        expect(got.note == want.note, "entry note" + what);
        expect(got.payload == want.payload, "entry payload" + what);
        expect(got.ip == want.ip, "entry ip" + what);
        expect(got.flagged == want.flagged, "entry flagged, set by migration 0001" + what);
        expect(got.priority == want.priority, "entry priority, set by migration 0002" + what);
    }
}

/// This build writes to the old database: an update that moves on_update_now,
/// an insert, a delete that cascades and sets null, and one new migration.
inline void exercise_writes(schemata::driver::Connection& db, const std::string& at) {
    const auto expect = [&](bool ok, std::string_view what) {
        if (!ok) {
            ::sch_test::fail(__FILE__, __LINE__, at + std::string(what));
        }
    };

    auto  people = load_owners(db);
    Entry added;
    {
        schemata::Context ctx(db, model());

        auto&      grace  = people[1];
        const auto before = grace.updated_at;
        ctx.track(grace);
        grace.handle = "Grace H";
        ctx.save_changes();

        const auto after = load_owners(db);
        expect(after[1].handle == "Grace H", "an update through this build did not land");
        expect(after[1].updated_at != before,
               "an update through this build did not move on_update_now");

        added.owner_id = people[2].id;
        added.amount   = 1.5;
        added.digest   = std::string(64, 'e');
        added.body     = "added by this build";
        added.note     = "new";
        added.payload  = bytes({0x09});
        added.ip       = bytes({10, 0, 0, 1});
        added.flagged  = true;
        added.priority = 99;
        ctx.add(added);
        ctx.save_changes();
        expect(added.id != 0, "an insert through this build was given no key");

        ctx.remove(people[0]);
        ctx.save_changes();
    }

    const auto survivors = load_owners(db);
    expect(survivors.size() == 2, "deleting ada did not delete one owner");
    for (const auto& person : survivors) {
        expect(!person.sponsor_id, "deleting a sponsor did not SET NULL on " + person.email);
    }
    const auto rows = load_entries(db);
    expect(rows.size() == 3, "deleting ada did not CASCADE to her two entries");

    auto more = migrations();
    more.push_back({"0003_note_the_silent",
                    "Give every entry without a note one",
                    {"UPDATE upgrade_entries SET note = 'none' WHERE note IS NULL"}});
    more.back().note = "every entry has a note";
    schemata::MigrateOptions by;
    by.applied_by    = "upgrade-test";
    const auto third = schemata::migrate(db, more, by);
    expect(third.applied == std::vector<std::string>{"0003_note_the_silent"},
           "a new migration did not apply over the baseline's history");

    // The history table gained its note columns in place: the baseline's rows
    // read as having none, the new one carries both.
    for (const auto& record : schemata::applied_migrations(db)) {
        const bool fresh = record.id == "0003_note_the_silent";
        expect(record.note == (fresh ? "every entry has a note" : ""),
               "the note of " + record.id + " reads back wrong");
        expect(record.applied_by == (fresh ? "upgrade-test" : ""),
               "applied_by of " + record.id + " reads back wrong");
    }
    for (const auto& row : load_entries(db)) {
        expect(row.note.has_value(), "migration 0003 did not reach entry " + row.digest.substr(0, 1));
    }
}

/// Whether a diff is the `on_update_now` trigger heal and nothing else.
///
/// The one change this build is allowed to make to a database an older
/// release built. SQLite has no ON UPDATE CURRENT_TIMESTAMP, so the clause is
/// a trigger, and its text changed: it finds its row by primary key rather
/// than by rowid -- which a WITHOUT ROWID table does not have and a column
/// called `rowid` hides -- and it uses `IS`, so a column holding NULL is
/// stamped like any other. Both were wrong in the old text, and the only way a
/// database carrying it gets the fix is for this build to replace it.
///
/// So it is additive, it needs no opt-in, and it happens once: the model's
/// fingerprint changed with the text, so the first run reads the live schema
/// instead of trusting the record, heals, and records the new one.
///
/// Anything else here is this build changing a schema it should have agreed
/// with, which is the whole point of these tests.
inline bool only_the_on_update_trigger_heal(const schemata::SchemaDiff&   diff,
                                            schemata::driver::Connection& db) {
    if (db.dialect() != schemata::Dialect::sqlite || diff.empty()) {
        return false;
    }
    for (const auto& op : diff.operations) {
        const bool trigger = op.kind == schemata::OperationKind::drop_trigger ||
                             op.kind == schemata::OperationKind::create_trigger;
        if (!trigger || op.severity == schemata::Severity::destructive) {
            return false;
        }
    }
    return true;
}

/// Everything this build is asked to do with a database the baseline built.
inline void take_over(std::string_view baseline, const OpenFn& open) {
    const std::string at = std::format("baseline {}: ", baseline);
    auto              db = open();

    // The first ensure_schema this build ever runs there, whichever way it goes:
    // the fingerprint matches and nothing is read, or it does not and the live
    // schema has to compare equal -- apart from the one heal above.
    const auto first  = schemata::ensure_schema(*db, model());
    const bool healed = only_the_on_update_trigger_heal(first.diff, *db);
    if (!healed && (first.applied != 0 || !first.diff.empty())) {
        ::sch_test::fail(__FILE__, __LINE__,
                         at + "ensure_schema changed a database the baseline built:\n" +
                             first.diff.report());
    }
    if (healed) {
        std::printf("        %s: healed the on_update_now trigger to this release's text\n",
                    std::string(baseline).c_str());
    }
    std::printf("        %s: ensure_schema %s\n", std::string(baseline).c_str(),
                first.skipped_by_fingerprint ? "trusted the baseline's fingerprint"
                                             : "read the live schema");

    // Attestation reads the live schema whatever the fingerprint said. Drift
    // here after a fingerprint match is the worst case: ensure_schema would
    // never read the schema again, so it would never heal it.
    const auto drift = schemata::verify_schema(*db, model());
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         at + "verify_schema reports drift on a database the baseline built:\n" +
                             drift.report());
    }

    // And the path a fingerprint match skips, taken on purpose: reading the
    // live schema and applying whatever this build thinks it lacks.
    schemata::DiffOptions full;
    full.ignore_fingerprint = true;
    const auto forced       = schemata::ensure_schema(*db, model(), full);
    if (forced.applied != 0 || !forced.diff.empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         at + "ensure_schema, reading the live schema, changed it:\n" +
                             forced.diff.report());
    }

    const auto migrated = schemata::migrate(*db, migrations());
    if (!migrated.applied.empty() || migrated.statements != 0) {
        std::string ids;
        for (const auto& id : migrated.applied) {
            ids += " " + id;
        }
        ::sch_test::fail(__FILE__, __LINE__,
                         at + "migrate ran migrations the baseline had already run:" + ids);
    }
    const auto history = schemata::applied_migrations(*db);
    if (history.size() != migrations().size() ||
        !std::all_of(history.begin(), history.end(), [](const auto& h) { return h.complete; })) {
        ::sch_test::fail(__FILE__, __LINE__, at + "the baseline's migration history reads back wrong");
    }

    check_rows(*db, at);
    exercise_writes(*db, at);

    const auto again = schemata::ensure_schema(*db, model(), full);
    if (again.applied != 0 || !schemata::verify_schema(*db, model()).empty()) {
        ::sch_test::fail(__FILE__, __LINE__,
                         at + "the schema drifted after this build wrote to it:\n" +
                             again.diff.report());
    }
}

/// The history table's key type on the MySQL family, lower-cased.
inline std::string history_key_type(schemata::driver::Connection& db) {
    auto stmt = db.prepare(
        "SELECT DATA_TYPE FROM information_schema.COLUMNS "
        "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME = '__schemata_migrations' "
        "AND COLUMN_KEY = 'PRI'");
    std::string type = stmt->step() ? stmt->get_string(0) : std::string{};
    std::transform(type.begin(), type.end(), type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return type;
}

} // namespace sch_upgrade
