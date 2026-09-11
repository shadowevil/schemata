#pragma once

// Live-server test configuration and scratch-database handling.
//
// Credentials come from the environment and never from source, presets or
// the CMake cache. A test that needs a server and has none configured skips
// rather than fails, so the suite stays green on a machine with no database.
//
//     SCHEMATA_TEST_MYSQL_HOST        default localhost
//     SCHEMATA_TEST_MYSQL_PORT        default 3306
//     SCHEMATA_TEST_MYSQL_USER
//     SCHEMATA_TEST_MYSQL_PASSWORD
//
//     SCHEMATA_TEST_MARIADB_HOST      default localhost
//     SCHEMATA_TEST_MARIADB_PORT      default 3307
//     SCHEMATA_TEST_MARIADB_USER
//     SCHEMATA_TEST_MARIADB_PASSWORD
//
// USER is the switch: unset means skip.

#include "harness.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include <schemata/core/identifier.h>
#include <schemata/driver/driver.h>
#include <schemata/mysql.h>

namespace sch_test {

/// How to open a connection for one engine.
///
/// Passed in rather than selected with a flag, so this header references
/// only the engine the including translation unit actually links. A shared
/// helper that named both factories would fail to link whenever only one
/// engine was built.
using ConnectFn =
    std::function<std::unique_ptr<schemata::driver::Connection>(schemata::MySqlOptions)>;

inline std::optional<std::string> env(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return std::nullopt;
    }
    return std::string(value);
}

inline std::string env_or(const char* name, std::string fallback) {
    return env(name).value_or(std::move(fallback));
}

/// Connection parameters for one engine, or nothing when unconfigured.
inline std::optional<schemata::MySqlOptions> server_options(std::string_view prefix,
                                                            std::uint16_t default_port) {
    const auto user = env(std::format("SCHEMATA_TEST_{}_USER", prefix).c_str());
    if (!user) {
        return std::nullopt;
    }

    schemata::MySqlOptions options;
    options.host = env_or(std::format("SCHEMATA_TEST_{}_HOST", prefix).c_str(), "localhost");
    options.port = static_cast<std::uint16_t>(
        std::stoi(env_or(std::format("SCHEMATA_TEST_{}_PORT", prefix).c_str(),
                         std::to_string(default_port))));
    options.user     = *user;
    options.password = env_or(std::format("SCHEMATA_TEST_{}_PASSWORD", prefix).c_str(), "");
    return options;
}

/// The prefix every scratch database name must carry.
///
/// Load-bearing: teardown refuses to drop anything that does not start with
/// it, which is what makes the suite safe to point at a server holding real
/// data.
inline constexpr std::string_view scratch_prefix = "schemata_test_";

inline std::string make_scratch_name() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto us  = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
    return std::format("{}{}", scratch_prefix, us);
}

/// Creates a scratch database on construction and drops it on destruction.
///
/// The rules, ordered by how much damage breaking them would do:
///
///  1. The name is generated here, never taken from configuration.
///  2. Teardown drops the exact name this object created, and nothing else.
///     It never enumerates databases, and never drops by pattern.
///  3. The prefix is re-checked immediately before the drop. A name that
///     somehow lost it is left alone.
///  4. Teardown never throws. A failure there must not mask the test
///     failure that caused it.
///
/// This applies to every server the suite touches, including ones believed
/// to be empty. An empty server today is not a promise about tomorrow.
class ScratchDatabase {
public:
    ScratchDatabase(schemata::MySqlOptions options, ConnectFn connect)
        : name_(make_scratch_name()), connect_(std::move(connect)) {
        admin_options_ = options;
        admin_options_.database.clear();

        // Connect with no default database, create the scratch one, then
        // reconnect into it. Nothing is issued unqualified beforehand.
        auto admin = connect_(admin_options_);
        admin->execute(std::format("CREATE DATABASE {}",
                                   schemata::quote_identifier(name_, admin->dialect())));

        options.database = name_;
        connection_      = connect_(options);
    }

    ScratchDatabase(const ScratchDatabase&)            = delete;
    ScratchDatabase& operator=(const ScratchDatabase&) = delete;

    ~ScratchDatabase() {
        // Rule 3: re-verify the prefix at the point of no return.
        if (!name_.starts_with(scratch_prefix)) {
            return;
        }
        try {
            connection_.reset();
            auto admin = connect_(admin_options_);
            admin->execute(std::format("DROP DATABASE IF EXISTS {}",
                                       schemata::quote_identifier(name_, admin->dialect())));
        } catch (...) {
            // Rule 4.
        }
    }

    [[nodiscard]] schemata::driver::Connection& db() const { return *connection_; }
    [[nodiscard]] const std::string&            name() const { return name_; }

    /// Open a further connection into the same scratch database.
    ///
    /// Needed by helpers that take an "open a connection" function rather
    /// than a connection, so that the scratch database's lifetime stays with
    /// this object and the drop still happens exactly once.
    [[nodiscard]] std::unique_ptr<schemata::driver::Connection> connect() const {
        auto options     = admin_options_;
        options.database = name_;
        return connect_(std::move(options));
    }

private:
    std::string                                   name_;
    ConnectFn                                     connect_;
    schemata::MySqlOptions                        admin_options_;
    std::unique_ptr<schemata::driver::Connection> connection_;
};

} // namespace sch_test
