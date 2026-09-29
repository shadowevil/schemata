#pragma once

// The MySQL-family half of the upgrade checks: the parts that need a server,
// and the one that needs a server user of its own.

#include "db_config.h"
#include "upgrade_checks.h"

#include <cstdint>
#include <exception>
#include <format>
#include <memory>
#include <string>
#include <string_view>

#include <schemata/mysql.h>
#include <schemata/schema/manage.h>
#include <schemata/schema/migrate.h>

namespace sch_upgrade {

/// Whether this run may create server users.
///
/// Opt-in on top of the credentials. A scratch database is contained; a user
/// is server-wide, and a server that is empty today is not a promise about
/// tomorrow -- so a test that makes one runs only where someone said so.
inline bool may_create_users(std::string_view prefix) {
    return sch_test::env(std::format("SCHEMATA_TEST_{}_CREATE_USERS", prefix).c_str())
               .value_or("") == "1";
}

/// A server user made for one test and dropped after it.
///
/// Held to the scratch database's rules: the name is generated here and
/// carries the scratch prefix, the drop names exactly that user and re-checks
/// the prefix first, and teardown never throws.
class ScratchUser {
public:
    ScratchUser(schemata::driver::Connection& admin, const std::string& database,
                std::string_view grants)
        : admin_(&admin), name_(sch_test::make_scratch_name()), password_("Upgrade-" + name_) {
        admin.execute(std::format("CREATE USER '{}'@'%' IDENTIFIED BY '{}'", name_, password_));
        admin.execute(std::format("GRANT {} ON `{}`.* TO '{}'@'%'", grants, database, name_));
    }

    ScratchUser(const ScratchUser&)            = delete;
    ScratchUser& operator=(const ScratchUser&) = delete;

    ~ScratchUser() {
        if (!name_.starts_with(sch_test::scratch_prefix)) {
            return;
        }
        try {
            admin_->execute(std::format("DROP USER IF EXISTS '{}'@'%'", name_));
        } catch (...) {
            std::printf("        could not drop scratch user %s\n", name_.c_str());
        }
    }

    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    [[nodiscard]] const std::string& password() const noexcept { return password_; }

private:
    schemata::driver::Connection* admin_;
    std::string                   name_;
    std::string                   password_;
};

/// The baseline's database, taken over by this build.
inline void take_over_on_server(std::string_view engine, std::string_view prefix,
                                std::uint16_t port, const sch_test::ConnectFn& connect) {
    const auto options = sch_test::server_options(prefix, port);
    if (!options) {
        SKIP(std::format("SCHEMATA_TEST_{}_USER not set", prefix));
    }
    for (const auto& baseline : baselines()) {
        sch_test::ScratchDatabase scratch(*options, connect);
        lay_down(engine, baseline, scratch.name());
        take_over(baseline, [&] { return scratch.connect(); });

        // Keyed as bytes now, whatever the baseline made it.
        auto db = scratch.connect();
        CHECK_EQ(history_key_type(*db), std::string("varbinary"));
    }
}

/// migrate(), run by a user who may CREATE but not ALTER.
///
/// That user could run data migrations under every earlier release: the
/// history table is created with IF NOT EXISTS, which CREATE covers. Converting
/// the history key needs ALTER, so a conversion that insisted on it would stop
/// a deploy that worked the day before the library was upgraded.
inline void migrate_without_alter(std::string_view engine, std::string_view prefix,
                                  std::uint16_t port, const sch_test::ConnectFn& connect) {
    const auto options = sch_test::server_options(prefix, port);
    if (!options) {
        SKIP(std::format("SCHEMATA_TEST_{}_USER not set", prefix));
    }
    if (!may_create_users(prefix)) {
        SKIP(std::format("SCHEMATA_TEST_{}_CREATE_USERS is not 1, and this test creates a "
                         "server user",
                         prefix));
    }

    const auto baseline = baselines().front();
    const auto at       = std::format("baseline {}, a user without ALTER: ", baseline);
    const auto expect   = [&](bool ok, std::string_view what) {
        if (!ok) {
            ::sch_test::fail(__FILE__, __LINE__, at + std::string(what));
        }
    };

    sch_test::ScratchDatabase scratch(*options, connect);
    lay_down(engine, baseline, scratch.name());

    // Declared in this order so they go in reverse: the limited session, then
    // the user, then the connection that drops it.
    auto              admin = scratch.connect();
    const ScratchUser user(*admin, scratch.name(), "SELECT, INSERT, UPDATE, DELETE, CREATE");

    auto limited_options     = *options;
    limited_options.user     = user.name();
    limited_options.password = user.password();
    limited_options.database = scratch.name();
    auto limited             = connect(limited_options);

    expect(schemata::ensure_schema(*limited, model()).applied == 0,
           "ensure_schema changed an unchanged schema");
    expect(schemata::verify_schema(*limited, model()).empty(), "verify_schema reports drift");

    auto more = migrations();
    more.push_back({"0003_note_the_silent",
                    "Give every entry without a note one",
                    {"UPDATE upgrade_entries SET note = 'none' WHERE note IS NULL"}});

    schemata::MigrateOptions by;
    by.applied_by = "limited";
    schemata::MigrateResult ran;
    try {
        ran = schemata::migrate(*limited, more, by);
    } catch (const std::exception& e) {
        ::sch_test::fail(__FILE__, __LINE__,
                         at + "migrate refused a data migration it ran before: " + e.what());
    }
    expect(ran.applied == std::vector<std::string>{"0003_note_the_silent"},
           "the new migration did not run");
    expect(history_key_type(*admin) != "varbinary",
           "the key was converted by a user who may not ALTER");
    // No room for applied_by without ALTER, and nothing refused over it.
    for (const auto& record : schemata::applied_migrations(*limited)) {
        expect(record.applied_by.empty(), "applied_by was recorded without its column");
    }

    // The first run by a user who may ALTER finishes the job.
    const auto finished = schemata::migrate(*admin, more);
    expect(finished.applied.empty(), "a migration ran twice");
    expect(history_key_type(*admin) == "varbinary",
           "a user who may ALTER did not convert the key");
    {
        auto stmt = admin->prepare(
            "SELECT COUNT(*) FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = DATABASE() "
            "AND TABLE_NAME = '__schemata_migrations' AND COLUMN_NAME IN ('note', 'applied_by')");
        expect(stmt->step() && stmt->get_int64(0) == 2,
               "a user who may ALTER did not add the note columns");
    }
}

} // namespace sch_upgrade
