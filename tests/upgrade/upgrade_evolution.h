#pragma once

// A model changed under this build, applied to a database an older one built.
//
// take_over() asks this build to leave an old database alone. This asks the
// next thing a user does: change the model and deploy. The first run of this
// build then meets an old schema and a new model at once, with no fingerprint
// to match, and has to work out the whole difference itself -- and nothing in
// the change below should need a rebuild or anything destructive to apply.

#include "upgrade_checks.h"

#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

#include <schemata/context/context.h>
#include <schemata/query/query.h>
#include <schemata/schema/differ.h>
#include <schemata/schema/manage.h>

namespace sch_upgrade::v2 {

/// Owner, with `handle` widened from 32 to 64.
struct Owner {
    std::int64_t                id = 0;
    std::string                 email;
    std::string                 handle;
    std::string                 status;
    schemata::Blob              token;
    std::optional<std::int64_t> sponsor_id;
    std::optional<std::int64_t> region_id;
    schemata::timestamp         created_at;
    schemata::timestamp         updated_at;
};

/// Entry, with a nullable column, a defaulted one and an index added.
struct Entry {
    std::int64_t                       id       = 0;
    std::int64_t                       owner_id = 0;
    double                             amount   = 0.0;
    std::string                        digest;
    std::string                        body;
    std::optional<std::string>         note;
    schemata::Blob                     payload;
    schemata::Blob                     ip;
    bool                               flagged  = false;
    std::int32_t                       priority = 0;
    std::optional<schemata::timestamp> reviewed_at;  // added, nullable
    std::int32_t                       score = 0;    // added, NOT NULL DEFAULT 0
};

/// A table the change adds, referencing an old one.
struct Tag {
    std::int64_t id       = 0;
    std::int64_t entry_id = 0;
    std::string  label;
};

} // namespace sch_upgrade::v2

template <>
struct schemata::Entity<sch_upgrade::v2::Owner> {
    static void describe(schemata::EntityBuilder<sch_upgrade::v2::Owner>& e) {
        e.table("upgrade_owners");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, email).max_length(190).unique();
        SCH_PROP(e, handle).max_length(64).collation("ci");  // was 32
        SCH_PROP(e, status)
            .max_length(16)
            .one_of({"active", "held (review)", "suspended"})
            .default_sql("'active'");
        SCH_PROP(e, token).max_length(16).fixed_length();
        SCH_PROP(e, sponsor_id).indexed();
        SCH_PROP(e, region_id).indexed();
        SCH_PROP(e, created_at).precision(0);
        SCH_PROP(e, updated_at).on_update_now();
        e.belongs_to<sch_upgrade::v2::Owner>(&sch_upgrade::v2::Owner::sponsor_id)
            .on_delete(schemata::ReferentialAction::set_null);
        e.belongs_to<sch_upgrade::Region>(&sch_upgrade::v2::Owner::region_id)
            .on_delete(schemata::ReferentialAction::set_null);
    }
};

template <>
struct schemata::Entity<sch_upgrade::v2::Entry> {
    static void describe(schemata::EntityBuilder<sch_upgrade::v2::Entry>& e) {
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
        SCH_PROP(e, reviewed_at);
        SCH_PROP(e, score).default_sql("0");
        e.index({"owner_id", "priority"}, false, "upgrade_entries_owner_priority");
        e.index({"digest"}, true, "upgrade_entries_digest");
        e.index({"flagged"}, false, "upgrade_entries_flagged");  // added
        e.belongs_to<sch_upgrade::v2::Owner>(&sch_upgrade::v2::Entry::owner_id)
            .on_delete(schemata::ReferentialAction::cascade);
    }
};

template <>
struct schemata::Entity<sch_upgrade::v2::Tag> {
    static void describe(schemata::EntityBuilder<sch_upgrade::v2::Tag>& e) {
        e.table("upgrade_tags");
        SCH_KEY(e, id).identity();
        SCH_PROP(e, entry_id).indexed();
        SCH_PROP(e, label).max_length(40);
        e.belongs_to<sch_upgrade::v2::Entry>(&sch_upgrade::v2::Tag::entry_id)
            .on_delete(schemata::ReferentialAction::cascade);
    }
};

namespace sch_upgrade {

inline const schemata::Model& model_v2() {
    static const schemata::Model m = [] {
        schemata::Model built;
        built.add<Region>().add<v2::Owner>().add<v2::Entry>().add<v2::Tag>();
        built.collation("ci", schemata::Dialect::mysql, "utf8mb4_0900_ai_ci")
            .collation("ci", schemata::Dialect::mariadb, "utf8mb4_general_ci")
            .collation("ci", schemata::Dialect::sqlite, "NOCASE");
        return built;
    }();
    return m;
}

/// The changed model, applied by this build's first run on the old database.
inline void evolve(std::string_view baseline, const OpenFn& open) {
    const std::string at     = std::format("baseline {}, model changed: ", baseline);
    const auto        expect = [&](bool ok, std::string_view what) {
        if (!ok) {
            ::sch_test::fail(__FILE__, __LINE__, at + std::string(what));
        }
    };
    auto db = open();

    // Default options: a destructive operation is refused with a throw, so
    // reaching the loop at all means none was proposed.
    const auto applied = schemata::ensure_schema(*db, model_v2());
    expect(!applied.diff.empty() && applied.applied != 0, "the change was not applied at all");
    std::string kinds;
    for (const auto& op : applied.diff.operations) {
        kinds += std::format(" {}({}{}{})", schemata::to_string(op.kind), op.table,
                             op.object.empty() ? "" : ".", op.object);
        if (op.kind == schemata::OperationKind::rebuild_table) {
            ::sch_test::fail(__FILE__, __LINE__,
                             at + "the change rebuilt " + op.table + ":\n" + applied.diff.report());
        }
    }
    std::printf("        %s: model change applied as%s\n", std::string(baseline).c_str(),
                kinds.c_str());

    const auto drift = schemata::verify_schema(*db, model_v2());
    if (!drift.empty()) {
        ::sch_test::fail(__FILE__, __LINE__, at + "drift after the change:\n" + drift.report());
    }
    schemata::DiffOptions full;
    full.ignore_fingerprint = true;
    expect(schemata::ensure_schema(*db, model_v2(), full).applied == 0,
           "a second run, reading the live schema, changed it again");

    // The old rows, read through the new model: nothing lost, the added
    // columns empty or at their default.
    auto rows = schemata::from<v2::Entry>(*db, model_v2())
                    .order_by(schemata::asc(&v2::Entry::digest))
                    .to_vector();
    const auto target = migrated_entries();
    expect(rows.size() == target.size(), "entry count after the change");
    for (std::size_t i = 0; i < rows.size() && i < target.size(); ++i) {
        const auto what = std::format(" (entry {})", target[i].digest.substr(0, 1));
        expect(rows[i].digest == target[i].digest, "entry digest" + what);
        expect(rows[i].body == target[i].body, "entry body" + what);
        expect(rows[i].amount == target[i].amount, "entry amount" + what);
        expect(!rows[i].reviewed_at.has_value(), "an added nullable column is not null" + what);
        expect(rows[i].score == 0, "an added column did not take its default" + what);
    }

    // The widened column holds what the old width could not. On SQLite the
    // differ proposes nothing for it, which is only right because nothing
    // there enforces the length; either way the value has to come back whole.
    const std::string wide_handle = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    {
        auto owners = schemata::from<v2::Owner>(*db, model_v2())
                          .order_by(schemata::asc(&v2::Owner::email))
                          .to_vector();
        expect(owners.size() == 3, "owner count after the change");
        if (!owners.empty()) {
            schemata::Context ctx(*db, model_v2());
            ctx.track(owners[0]);
            owners[0].handle = wide_handle;
            ctx.save_changes();
        }
        const auto reread = schemata::from<v2::Owner>(*db, model_v2())
                                .order_by(schemata::asc(&v2::Owner::email))
                                .to_vector();
        expect(!reread.empty() && reread[0].handle == wide_handle,
               "a 64-character handle did not survive the widened column");
    }

    // Written through the new model: an old row updated, a row added to the
    // new table, and a delete cascading into it.
    v2::Tag tag;
    {
        schemata::Context ctx(*db, model_v2());
        auto&             first = rows[0];
        ctx.track(first);
        first.score       = 5;
        first.reviewed_at = sch_upgrade::at(2026, 9, 1, 12, 0, 0, 0);  // `at` here is the label
        ctx.save_changes();

        tag.entry_id = first.id;
        tag.label    = "reviewed";
        ctx.add(tag);
        ctx.save_changes();
        expect(tag.id != 0, "a row in the added table was given no key");

        ctx.remove(first);
        ctx.save_changes();
    }
    const auto tags = schemata::from<v2::Tag>(*db, model_v2()).to_vector();
    expect(tags.empty(), "deleting an old entry did not CASCADE into the added table");
    expect(schemata::verify_schema(*db, model_v2()).empty(), "drift after writing through the change");
}

} // namespace sch_upgrade
