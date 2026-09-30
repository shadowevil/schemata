#pragma once

// What the library has learned about the server by asking it, kept on the
// connection that asked.
//
// Internal: not installed, not part of the public surface. Reached through
// `detail::session_facts()`, which `driver::Connection` befriends.

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <schemata/driver/driver.h>

namespace schemata::detail {

/// Answers one connection had from the server, kept so a later call on it
/// need not ask again.
///
/// Forgotten, along with the statement cache, whenever
/// `Connection::clear_statement_cache()` runs: a `USE` or DDL through the
/// connection, a pool's catch-up after DDL another lease sent or
/// `ConnectionPool::clear_statement_caches()`, and a call of either by the
/// caller. `reset_session()` forgets only what the session held: the unique
/// keys, since a temporary table goes with it. Always kept, whether the
/// statement cache is on or not: it is a few names per table, and it goes
/// stale by the same rules the cache does.
struct SessionFacts {
    /// The column sets a MySQL-family upsert may key on, for a table the model
    /// does not hold, as `SHOW INDEX` reported them: by the target schema as
    /// resolved (empty for the session's default) and the table as the caller
    /// named it.
    ///
    /// Unbounded, but bounded by the catalog -- one entry per table upserted
    /// into -- and emptied on every session reset.
    std::map<std::pair<std::string, std::string>, std::vector<std::vector<std::string>>>
        unique_keys;

    /// Target schemas a multi-row write found on the server, by physical name.
    /// The server's, not the session's, so kept across a session reset: a
    /// pooled caller asks once per connection, not once per lease.
    std::set<std::string> schemas;

    /// Forget what the session held, keeping what is the server's.
    void forget_session() noexcept { unique_keys.clear(); }

    void clear() noexcept {
        unique_keys.clear();
        schemas.clear();
    }
};

} // namespace schemata::detail
