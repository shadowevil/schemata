// Connection pool mechanics, against a fake connection.
//
// No engine and no server. The pool's job is bookkeeping -- how many
// connections exist, which are handed out, which are still alive -- and a
// fake makes every one of those observable and deterministic. Killing a real
// server's connection on cue to test the liveness check is not something a
// test can do reliably; setting a bool is.

#include "harness.h"
#include "sample_model.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <type_traits>
#include <utility>

#include <schemata/context/context.h>
#include <schemata/context/pool.h>
#include <schemata/core/error.h>

#include "driver/session_facts.h"

using namespace schemata;

namespace {

/// Counters shared by every fake connection a factory produces.
struct Ledger {
    std::atomic<int> opened{0};
    std::atomic<int> closed{0};
};

/// A statement with no rows, for a statement cache to keep.
class FakeStatement final : public driver::Statement {
public:
    void               bind_null(int) override {}
    void               bind(int, bool) override {}
    void               bind(int, std::int64_t) override {}
    void               bind(int, std::uint64_t) override {}
    void               bind(int, double) override {}
    void               bind(int, std::string_view) override {}
    void               bind(int, std::span<const std::byte>) override {}
    [[nodiscard]] int  parameter_count() const override { return 0; }
    [[nodiscard]] bool step() override { return false; }
    void               reset() override {}

    [[nodiscard]] int                    column_count() const override { return 0; }
    [[nodiscard]] std::string            column_name(int) const override { return {}; }
    [[nodiscard]] bool                   is_null(int) const override { return true; }
    [[nodiscard]] bool                   get_bool(int) const override { return false; }
    [[nodiscard]] std::int64_t           get_int64(int) const override { return 0; }
    [[nodiscard]] double                 get_double(int) const override { return 0; }
    [[nodiscard]] std::string            get_string(int) const override { return {}; }
    [[nodiscard]] std::vector<std::byte> get_blob(int) const override { return {}; }
};

class FakeConnection final : public driver::Connection {
public:
    explicit FakeConnection(Ledger& ledger) : ledger_(&ledger) { ++ledger_->opened; }
    ~FakeConnection() override {
        clear_statement_cache();
        ++ledger_->closed;
    }

    [[nodiscard]] Dialect     dialect() const noexcept override { return reported; }
    [[nodiscard]] std::string server_version() const override { return "fake"; }

    [[nodiscard]] std::unique_ptr<driver::Statement> prepare(std::string_view) override {
        if (preparable) {
            return std::make_unique<FakeStatement>();
        }
        throw std::logic_error("fake connection cannot prepare");
    }

    /// What a driver does once the engine has finished `sql`: DDL empties the
    /// statement cache and is counted.
    void ran(std::string_view sql) { after_statement(sql); }

    /// Whether `prepare()` hands out a `FakeStatement` rather than throwing.
    bool preparable = false;

    void                       execute(std::string_view) override {}
    [[nodiscard]] std::int64_t affected_rows() const override { return 0; }
    [[nodiscard]] std::int64_t last_insert_id() const override { return 0; }

    void do_begin() override {}
    void do_commit() override {
        if (commit_fails) {
            throw query_error("fake: database is locked", Dialect::sqlite, 5);
        }
        if (commit_loses_connection) {
            throw connection_error("fake: lost connection during query", reported, 2013);
        }
    }
    void do_rollback() override {
        ++rollbacks;
        if (rollback_fails) {
            throw connection_error("fake: gone", Dialect::sqlite, 0);
        }
    }
    void savepoint(std::string_view) override {}
    void release_savepoint(std::string_view) override {}
    void rollback_to(std::string_view) override {}

    [[nodiscard]] bool is_alive() override {
        ++pings;
        return alive;
    }
    void do_reset_session() override { ++session_resets; }

    int pings          = 0;
    int session_resets = 0;

    [[nodiscard]] std::optional<bool> server_in_transaction() const override {
        return server_open;
    }

    /// Flipped by a test to simulate a server that hung up while idle.
    bool alive = true;

    /// What the fake "server" says about the transaction; nothing by default,
    /// so the count stands alone as it does for a driver that cannot say.
    std::optional<bool> server_open;

    bool commit_fails   = false;
    bool rollback_fails = false;
    int  rollbacks      = 0;

    /// Which engine this fake claims to be.
    Dialect reported = Dialect::sqlite;

    /// The COMMIT reaches the server and the connection dies before its reply.
    bool commit_loses_connection = false;

private:
    Ledger* ledger_;
};

} // namespace

// ---------------------------------------------------------------------------

TEST(core, a_lease_returns_its_connection_on_destruction) {
    Ledger         ledger;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });

    {
        auto lease = pool.acquire();
        CHECK(lease.valid());
        CHECK_EQ(pool.in_use(), std::size_t{1});
        CHECK_EQ(pool.idle(), std::size_t{0});
    }

    CHECK_EQ(pool.in_use(), std::size_t{0});
    CHECK_EQ(pool.idle(), std::size_t{1});
    CHECK_EQ(ledger.opened.load(), 1);
}

TEST(core, a_returned_connection_is_reused_rather_than_reopened) {
    // The whole point of a pool: the second checkout must not pay a
    // handshake.
    Ledger         ledger;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });

    { auto first = pool.acquire(); }
    { auto second = pool.acquire(); }

    CHECK_EQ(ledger.opened.load(), 1);
}

TEST(core, concurrent_leases_get_different_connections) {
    Ledger         ledger;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });

    auto first  = pool.acquire();
    auto second = pool.acquire();

    CHECK(&first.get() != &second.get());
    CHECK_EQ(pool.in_use(), std::size_t{2});
    CHECK_EQ(ledger.opened.load(), 2);
}

TEST(core, the_pool_stops_opening_at_max_size) {
    Ledger      ledger;
    PoolOptions options;
    options.max_size         = 2;
    options.checkout_timeout = std::chrono::milliseconds{50};

    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    auto first  = pool.acquire();
    auto second = pool.acquire();

    // Nothing free, so this waits and then reports the limit rather than
    // blocking for ever or silently opening a third.
    CHECK_THROWS_AS(pool.acquire(), schemata::connection_error);
    CHECK_EQ(ledger.opened.load(), 2);
}

TEST(core, a_waiting_checkout_succeeds_once_a_lease_is_returned) {
    Ledger      ledger;
    PoolOptions options;
    options.max_size         = 1;
    options.checkout_timeout = std::chrono::seconds{5};

    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    auto held = pool.acquire();

    std::thread releaser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds{30});
        held.release();
    });

    // Blocks until the other thread gives the connection back.
    auto taken = pool.acquire();
    CHECK(taken.valid());
    releaser.join();

    CHECK_EQ(ledger.opened.load(), 1);
}

TEST(core, a_dead_connection_is_discarded_and_replaced_on_checkout) {
    // MySQL closes an idle connection after wait_timeout without telling
    // anyone. Handing one back unchecked would fail on the first statement
    // after a quiet night, which is the bug the validation exists to stop.
    Ledger         ledger;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });

    {
        auto lease = pool.acquire();
        static_cast<FakeConnection&>(lease.get()).alive = false;
    }
    CHECK_EQ(pool.idle(), std::size_t{1});

    auto fresh = pool.acquire();
    CHECK(fresh.valid());
    CHECK(static_cast<FakeConnection&>(fresh.get()).alive);

    // The dead one was closed and a new one opened in its place.
    CHECK_EQ(ledger.opened.load(), 2);
    CHECK_EQ(ledger.closed.load(), 1);
}

TEST(core, a_discarded_lease_is_closed_rather_than_returned) {
    // For a connection whose state is no longer known -- a half-consumed
    // result, an abandoned transaction. Reusing it would spread the problem.
    Ledger         ledger;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });

    {
        auto lease = pool.acquire();
        lease.discard();
    }

    CHECK_EQ(pool.idle(), std::size_t{0});
    CHECK_EQ(pool.in_use(), std::size_t{0});
    CHECK_EQ(ledger.closed.load(), 1);

    // The slot came back, so the pool can still open another.
    auto next = pool.acquire();
    CHECK(next.valid());
}

TEST(core, an_idle_connection_past_its_lifetime_is_evicted) {
    Ledger      ledger;
    PoolOptions options;
    options.max_idle = std::chrono::seconds{0};  // expire immediately

    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    { auto lease = pool.acquire(); }
    CHECK_EQ(pool.idle(), std::size_t{1});

    auto fresh = pool.acquire();
    CHECK_EQ(ledger.opened.load(), 2);
    CHECK_EQ(ledger.closed.load(), 1);
}

TEST(core, min_size_keeps_connections_open_past_their_idle_lifetime) {
    // So a bursty workload does not pay the handshake every time it goes
    // quiet.
    Ledger      ledger;
    PoolOptions options;
    options.min_size = 1;
    options.max_idle = std::chrono::seconds{0};

    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    { auto lease = pool.acquire(); }
    auto reused = pool.acquire();
    CHECK_EQ(ledger.opened.load(), 1);
}

TEST(core, close_idle_drops_what_is_not_in_use) {
    Ledger         ledger;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });

    auto held = pool.acquire();
    { auto spare = pool.acquire(); }
    CHECK_EQ(pool.idle(), std::size_t{1});

    pool.close_idle();
    CHECK_EQ(pool.idle(), std::size_t{0});
    CHECK_EQ(pool.in_use(), std::size_t{1});
    CHECK(held.valid());
}

TEST(core, a_factory_that_throws_does_not_leak_the_slot) {
    // A failed connect must give its reservation back, or the pool counts
    // down to zero capacity one failure at a time and then refuses for ever.
    PoolOptions options;
    options.max_size         = 1;
    options.checkout_timeout = std::chrono::milliseconds{50};

    bool           fail = true;
    Ledger         ledger;
    ConnectionPool pool(
        [&]() -> std::unique_ptr<driver::Connection> {
            if (fail) {
                throw connection_error("refused", Dialect::sqlite, 1);
            }
            return std::make_unique<FakeConnection>(ledger);
        },
        options);

    CHECK_THROWS_AS(pool.acquire(), schemata::connection_error);

    fail = false;
    auto lease = pool.acquire();
    CHECK(lease.valid());
}

TEST(core, a_lease_may_outlive_its_pool) {
    // A pool is usually a long-lived member and a lease a local inside a
    // worker, so shutdown order is easy to get wrong. The shared state is
    // kept alive by the leases, so returning one after the pool is gone
    // closes the connection instead of writing through a dangling pointer.
    Ledger ledger;
    {
        ConnectionPool::Lease lease;
        {
            ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });
            lease = pool.acquire();
        }
        CHECK(lease.valid());
        CHECK_NOTHROW(lease.get().execute("SELECT 1"));
    }
    CHECK_EQ(ledger.closed.load(), 1);
}

TEST(core, many_threads_can_share_one_pool) {
    Ledger      ledger;
    PoolOptions options;
    options.max_size         = 4;
    options.checkout_timeout = std::chrono::seconds{10};

    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    std::atomic<int>         acquired{0};
    std::vector<std::thread> workers;
    for (int i = 0; i < 8; ++i) {
        workers.emplace_back([&] {
            for (int n = 0; n < 25; ++n) {
                auto lease = pool.acquire();
                CHECK(lease.valid());
                ++acquired;
            }
        });
    }
    for (auto& worker : workers) {
        worker.join();
    }

    CHECK_EQ(acquired.load(), 200);
    // Never more than the cap, however many threads asked at once.
    CHECK(ledger.opened.load() <= 4);
    CHECK(pool.in_use() == std::size_t{0});
}

TEST(core, a_pool_needs_a_factory_and_a_positive_size) {
    CHECK_THROWS_AS(ConnectionPool(nullptr), schemata::connection_error);

    PoolOptions options;
    options.max_size = 0;
    Ledger ledger;
    CHECK_THROWS_AS(
        ConnectionPool([&] { return std::make_unique<FakeConnection>(ledger); }, options),
        schemata::connection_error);
}

TEST(core, a_waiter_survives_the_pool_being_destroyed) {
    // The other half of "a lease may outlive its pool", and the half that
    // rule does not cover: a thread blocked in acquire() holds no lease, so
    // nothing it owns keeps the pool's shared state reachable. acquire()
    // used to read the pool's own member across the wait, which meant a
    // woken thread dereferenced a destroyed object -- along with the mutex
    // it was about to relock.
    //
    // The outstanding lease here keeps the *state* alive on purpose: the
    // fault was never about the state going away, it was about reading the
    // pointer to it out of a pool that had.
    Ledger      ledger;
    PoolOptions options;
    options.max_size         = 1;
    options.checkout_timeout = std::chrono::seconds{10};

    auto pool = std::make_unique<ConnectionPool>(
        [&] { return std::make_unique<FakeConnection>(ledger); }, options);

    auto held = pool->acquire();

    std::atomic<bool> waiting{false};
    std::atomic<bool> threw{false};
    std::atomic<bool> returned{false};

    std::thread waiter([&] {
        waiting = true;
        try {
            auto taken = pool->acquire();
        } catch (const connection_error&) {
            threw = true;
        }
        returned = true;
    });

    while (!waiting) {
        std::this_thread::yield();
    }
    // Long enough that the waiter is parked in wait_until rather than still
    // on its way there, and far short of the ten-second checkout timeout.
    std::this_thread::sleep_for(std::chrono::milliseconds{50});

    const auto destroyed_at = std::chrono::steady_clock::now();
    pool.reset();

    waiter.join();
    const auto waited = std::chrono::steady_clock::now() - destroyed_at;

    CHECK(returned.load());
    CHECK(threw.load());

    // Woken by the destructor rather than left to time out. Without the
    // notify this passes only after the full checkout_timeout, which is the
    // difference between a clean shutdown and a ten-second stall.
    CHECK(waited < std::chrono::seconds{5});

    // The lease still works, and still closes its connection, exactly as
    // a_lease_may_outlive_its_pool requires.
    CHECK(held.valid());
    CHECK_NOTHROW(held.get().execute("SELECT 1"));
    held.release();
    CHECK_EQ(ledger.closed.load(), 1);
}

// ---------------------------------------------------------------------------
// Transactions across a connection changing hands
// ---------------------------------------------------------------------------

TEST(core, a_connection_returned_mid_transaction_is_rolled_back_first) {
    // The next borrower silently joined a transaction somebody else abandoned:
    // its saves reported success and were never committed, and it was told
    // about "a transaction you opened" that it never opened.
    Ledger      ledger;
    PoolOptions options;
    options.max_size = 1;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    {
        auto lease = pool.acquire();
        lease->begin();
    }

    auto next = pool.acquire();
    CHECK(!next->in_transaction());
    CHECK_EQ(static_cast<FakeConnection&>(next.get()).rollbacks, 1);
    CHECK_EQ(ledger.opened.load(), 1);
}

TEST(core, a_transaction_the_count_never_saw_is_rolled_back_on_return_too) {
    // A BEGIN sent as raw SQL, or a SQLite SAVEPOINT outside a transaction,
    // opens one the count knows nothing about. Where the server can say so,
    // that is enough to roll it back before the next borrower inherits it.
    Ledger      ledger;
    PoolOptions options;
    options.max_size = 1;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    {
        auto lease = pool.acquire();
        static_cast<FakeConnection&>(lease.get()).server_open = true;
    }

    auto next = pool.acquire();
    CHECK_EQ(static_cast<FakeConnection&>(next.get()).rollbacks, 1);
}

TEST(core, a_connection_that_cannot_roll_back_on_return_is_closed) {
    Ledger         ledger;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); });

    {
        auto lease = pool.acquire();
        static_cast<FakeConnection&>(lease.get()).rollback_fails = true;
        lease->begin();
    }

    CHECK_EQ(pool.idle(), std::size_t{0});
    CHECK_EQ(pool.in_use(), std::size_t{0});
    CHECK_EQ(ledger.closed.load(), 1);
}

TEST(core, no_two_transactions_share_a_generation_across_connections) {
    // Every connection counted its own generations from zero, so staging left
    // over from one connection's first transaction passed as live in another
    // connection's first transaction.
    Ledger         ledger;
    FakeConnection a(ledger);
    FakeConnection b(ledger);

    a.begin();
    b.begin();
    CHECK(a.transaction_generation() != b.transaction_generation());
    a.commit();
    b.commit();

    b.begin();
    a.begin();
    CHECK(a.transaction_generation() != b.transaction_generation());
}

TEST(core, a_commit_refused_with_the_transaction_still_open_rolls_it_back) {
    // SQLite's busy COMMIT leaves the transaction active. The connection used
    // to clear its count and send nothing, so nothing could ever close it.
    Ledger         ledger;
    FakeConnection f(ledger);

    f.begin();
    f.commit_fails = true;
    f.server_open  = true;
    CHECK_THROWS_AS(f.commit(), schemata::query_error);
    CHECK_EQ(f.rollbacks, 1);
    CHECK(!f.in_transaction());

    // Where the server says the refused COMMIT did end it, nothing is sent.
    f.server_open = std::nullopt;
    f.begin();
    f.server_open = false;
    CHECK_THROWS_AS(f.commit(), schemata::query_build_error);
    CHECK_EQ(f.rollbacks, 1);
}

TEST(core, a_commit_that_loses_its_connection_has_an_unknown_outcome) {
    // A server that ran the COMMIT and a connection that died before the
    // reply look, from the client, exactly like a COMMIT that never arrived.
    // It used to be reported as the second, so the work went back to pending
    // and the retry wrote it again.
    Ledger         ledger;
    FakeConnection f(ledger);
    f.reported = Dialect::mysql;

    f.begin();
    f.commit_loses_connection = true;  // and nothing is left to ask afterwards
    try {
        f.commit();
        CHECK(false);
    } catch (const connection_error& e) {
        CHECK(std::string_view(e.what()).find("unknown") != std::string_view::npos);
        CHECK_EQ(e.native_code(), 2013);
    }
    CHECK(!f.in_transaction());
    CHECK(f.transaction_loss() == driver::Connection::TransactionLoss::outcome_unknown);
    CHECK_EQ(f.rollbacks, 0);

    // SQLite is a library, not a peer: its COMMIT has no reply to lose, and a
    // COMMIT it refused did not happen. Met with the same silence as above --
    // server_open unset -- so it is the dialect alone that decides.
    FakeConnection lite(ledger);
    lite.begin();
    lite.commit_loses_connection = true;
    CHECK_THROWS_AS(lite.commit(), schemata::connection_error);
    CHECK(lite.transaction_loss() == driver::Connection::TransactionLoss::none);
}

TEST(core, transaction_control_is_refused_inside_a_transaction_before_it_is_sent) {
    // The fake cannot prepare anything, so a statement that reaches the driver
    // fails with logic_error and one refused beforehand with query_build_error.
    Ledger         ledger;
    FakeConnection f(ledger);

    const auto refused = [&](std::string_view sql) {
        try {
            (void)schemata::execute_sql(f, sql);
        } catch (const query_build_error&) {
            return true;
        } catch (const std::logic_error&) {
            return false;
        }
        return false;
    };

    // Outside a transaction it is the caller's own business, as it always was.
    CHECK(!refused("COMMIT"));
    CHECK(!refused("BEGIN"));

    f.begin();
    for (const std::string_view sql :
         {"COMMIT", "commit work", "COMMIT AND CHAIN", "ROLLBACK", "  rollback\n",
          "ROLLBACK WORK", "BEGIN", "begin immediate transaction", "START TRANSACTION",
          "start transaction read only", "END", "end transaction", "XA START 'x'",
          "xa commit 'x'", "SET autocommit = 0", "set session autocommit=1",
          "SET LOCAL autocommit = 1", "SET @@autocommit = 0", "SET @@session.autocommit = 0",
          "SET sql_mode = '', autocommit = 0", "-- why\nCOMMIT", "# why\nCOMMIT",
          "/* why */ COMMIT", "/* one */ /* two */\n\tCOMMIT", "/*!40101 SET autocommit = 0 */",
          "COMMIT;"}) {
        if (!refused(sql)) {
            CHECK_EQ(std::string("refused: ") + std::string(sql), std::string("not refused"));
        }
    }

    for (const std::string_view sql :
         {"ROLLBACK TO sp", "ROLLBACK TO SAVEPOINT sp", "rollback transaction to savepoint sp",
          "ROLLBACK WORK TO SAVEPOINT sp", "SAVEPOINT sp", "RELEASE SAVEPOINT sp",
          "SELECT 'COMMIT'", "UPDATE t SET committed = 1", "COMMITTED", "SET @autocommit = 0",
          "SET sql_mode = ''", "SET @@global.autocommit = 0", "CALL p()",
          "BEGIN NOT ATOMIC SELECT 1; END", "-- COMMIT\nSELECT 1", "/* COMMIT */ SELECT 1",
          "INSERT INTO t (v) VALUES ('BEGIN')"}) {
        if (refused(sql)) {
            CHECK_EQ(std::string("not refused: ") + std::string(sql), std::string("refused"));
        }
    }

    // Every raw reader refuses it too, before anything is prepared.
    CHECK_THROWS_AS(schemata::rows_from_sql<std::int64_t>(f, "COMMIT"), query_build_error);
    Model model;
    model.add<sample::User>().add<sample::Post>();
    CHECK_THROWS_AS(schemata::from_sql<sample::User>(f, model, "ROLLBACK"), query_build_error);

    // Refused, not ended: the transaction is still there to finish properly.
    CHECK(f.in_transaction());
    CHECK_NOTHROW(f.commit());
}

// ---------------------------------------------------------------------------
// Lifetimes at the front door
// ---------------------------------------------------------------------------

// A Context outlives the expression that made it, so a temporary Model would
// dangle from the first call onwards. ChangeTracker has refused this from the
// start; Context had not, and the failure was quiet rather than loud --
// ensure_schema() read a destroyed Model, found no tables, created nothing and
// reported success.
//
// `Context ctx(db, make_app_model())` is exactly the shape the scaffolder's
// generated factory invites, which is what makes it worth a compile error.
static_assert(!std::is_constructible_v<schemata::Context, schemata::driver::Connection&,
                                       schemata::Model&&>,
              "Context must refuse a temporary Model");
static_assert(!std::is_constructible_v<schemata::Context, schemata::ConnectionPool::Lease,
                                       schemata::Model&&>,
              "Context over a lease must refuse a temporary Model too");
static_assert(std::is_constructible_v<schemata::Context, schemata::driver::Connection&,
                                      const schemata::Model&>,
              "an lvalue Model is the ordinary case and must still work");
static_assert(!std::is_constructible_v<schemata::ChangeTracker, schemata::Model&&>,
              "the guard this was copied from");

// The same hole one layer down. A Query keeps a pointer to its Model in the
// plan it builds, so `Query<T> q(db, make_model())` compiled and crashed on
// first use -- and `auto q = from<T>(db, make_model())` is the same thing
// spelled through the free function.
static_assert(!std::is_constructible_v<schemata::Query<sample::User>,
                                       schemata::driver::Connection&, schemata::Model&&>,
              "Query must refuse a temporary Model");
static_assert(std::is_constructible_v<schemata::Query<sample::User>,
                                      schemata::driver::Connection&, const schemata::Model&>,
              "a Query over an lvalue Model must still work");
static_assert(!std::is_constructible_v<schemata::QueryPlan, schemata::Model&&,
                                       const schemata::Table&, schemata::Dialect>,
              "QueryPlan keeps the Model too");

namespace {

template <typename M>
constexpr bool from_accepts = requires(schemata::driver::Connection& c, M&& m) {
    schemata::from<sample::User>(c, std::forward<M>(m));
};

} // namespace

static_assert(!from_accepts<schemata::Model>, "from<T>() must refuse a temporary Model");
static_assert(from_accepts<const schemata::Model&>, "from<T>() over an lvalue Model must work");

TEST(core, a_connection_returned_recently_is_not_pinged_again) {
    Ledger      ledger;
    PoolOptions options;
    options.validate_after = std::chrono::minutes(1);
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    FakeConnection* fake = nullptr;
    {
        auto lease = pool.acquire();
        fake       = static_cast<FakeConnection*>(&lease.get());
    }
    { auto again = pool.acquire(); }
    CHECK_EQ(fake->pings, 0);

    PoolOptions every;
    ConnectionPool strict([&] { return std::make_unique<FakeConnection>(ledger); }, every);
    {
        auto lease = strict.acquire();
        fake       = static_cast<FakeConnection*>(&lease.get());
    }
    { auto again = strict.acquire(); }
    CHECK_EQ(fake->pings, 1);
}

TEST(core, a_failed_factory_is_not_tried_again_inside_the_backoff) {
    Ledger      ledger;
    int         attempts = 0;
    PoolOptions options;
    options.connect_backoff = std::chrono::minutes(1);
    ConnectionPool pool(
        [&]() -> std::unique_ptr<driver::Connection> {
            ++attempts;
            throw connection_error("fake: server is down", Dialect::mysql, 2003);
        },
        options);

    CHECK_THROWS_AS((void)pool.acquire(), connection_error);
    // The factory's own exception again, not one standing in for it: a
    // caller deciding whether to retry reads the code.
    bool rethrown = false;
    try {
        (void)pool.acquire();
    } catch (const connection_error& e) {
        rethrown = true;
        CHECK_EQ(std::string(e.what()), std::string("fake: server is down"));
        CHECK(e.dialect() == Dialect::mysql);
        CHECK_EQ(e.native_code(), 2003);
    }
    CHECK(rethrown);
    CHECK_EQ(attempts, 1);

    // Whatever it threw, database error or not.
    ConnectionPool other(
        [&]() -> std::unique_ptr<driver::Connection> {
            ++attempts;
            throw std::runtime_error("fake: no route");
        },
        options);
    CHECK_THROWS_AS((void)other.acquire(), std::runtime_error);
    CHECK_THROWS_AS((void)other.acquire(), std::runtime_error);
    CHECK_EQ(attempts, 2);
}

TEST(core, a_pool_may_keep_the_session_across_a_return) {
    Ledger      ledger;
    PoolOptions options;
    options.reset_session_on_return = false;
    ConnectionPool pool([&] { return std::make_unique<FakeConnection>(ledger); }, options);

    FakeConnection* fake = nullptr;
    {
        auto lease = pool.acquire();
        fake       = static_cast<FakeConnection*>(&lease.get());
        lease->begin();
    }
    // The transaction still goes; the session stays.
    CHECK_EQ(fake->session_resets, 0);
    CHECK_EQ(fake->rollbacks, 1);

    ConnectionPool resetting([&] { return std::make_unique<FakeConnection>(ledger); });
    {
        auto lease = resetting.acquire();
        fake       = static_cast<FakeConnection*>(&lease.get());
    }
    CHECK_EQ(fake->session_resets, 1);
}

namespace {

/// A pool of two that keeps sessions, over fakes that can prepare, each with
/// a statement cache.
ConnectionPool keeping_pool(Ledger& ledger) {
    PoolOptions options;
    options.max_size                       = 2;
    options.reset_session_on_return        = false;
    options.statement_cache.max_statements = 4;
    return ConnectionPool(
        [counters = &ledger] {
            auto fake        = std::make_unique<FakeConnection>(*counters);
            fake->preparable = true;
            return fake;
        },
        options);
}

/// Both of the pool's connections, each with one statement cached.
std::pair<FakeConnection*, FakeConnection*> both_cached(ConnectionPool& pool) {
    auto one = pool.acquire();
    auto two = pool.acquire();
    (void)one->prepare_cached("SELECT 1");
    (void)two->prepare_cached("SELECT 1");
    CHECK_EQ(one->cached_statements(), std::size_t{1});
    CHECK_EQ(two->cached_statements(), std::size_t{1});
    return {static_cast<FakeConnection*>(&*one), static_cast<FakeConnection*>(&*two)};
}

} // namespace

TEST(core, a_connection_counts_the_ddl_it_ran) {
    Ledger         ledger;
    FakeConnection f(ledger);
    f.ran("SELECT 1");
    f.ran("USE other");
    CHECK_EQ(f.schema_changes_seen(), std::uint64_t{0});
    f.ran("ALTER TABLE t RENAME COLUMN a TO b");
    f.ran("CREATE TEMPORARY TABLE scratch (id INT)");
    CHECK_EQ(f.schema_changes_seen(), std::uint64_t{2});
    f.clear_statement_cache();
    f.reset_session();
    CHECK_EQ(f.schema_changes_seen(), std::uint64_t{2});
}

// What a connection learned of its server is forgotten with its statement
// cache, save the target schemas a write found: a session reset takes the
// unique keys, a temporary table's going with the session, and keeps those,
// which are the server's. A pooled caller asks for a schema once per
// connection, not once per lease.
TEST(core, a_session_reset_keeps_the_schemas_a_write_found) {
    Ledger         ledger;
    FakeConnection f(ledger);
    const auto     learn = [&] {
        auto& facts = detail::session_facts(f);
        facts.schemas.insert("world");
        facts.unique_keys[{"world", "t"}] = {{"id"}};
    };
    const auto schemas = [&] { return detail::session_facts(f).schemas.size(); };
    const auto keys    = [&] { return detail::session_facts(f).unique_keys.size(); };

    learn();
    f.reset_session();
    CHECK_EQ(schemas(), std::size_t{1});
    CHECK_EQ(keys(), std::size_t{0});

    for (const std::string_view forgets :
         {"USE other", "ALTER TABLE t ADD UNIQUE (code)", "DROP DATABASE world"}) {
        learn();
        f.ran(forgets);
        CHECK_EQ(schemas(), std::size_t{0});
        CHECK_EQ(keys(), std::size_t{0});
    }
    learn();
    f.clear_statement_cache();
    CHECK_EQ(schemas(), std::size_t{0});
    CHECK_EQ(keys(), std::size_t{0});

    // Through a pool that resets on return, and one catching up.
    ConnectionPool  pool([&] { return std::make_unique<FakeConnection>(ledger); });
    FakeConnection* fake = nullptr;
    {
        auto lease  = pool.acquire();
        fake        = static_cast<FakeConnection*>(&*lease);
        auto& facts = detail::session_facts(*fake);
        facts.schemas.insert("world");
        facts.unique_keys[{"world", "t"}] = {{"id"}};
    }
    CHECK_EQ(fake->session_resets, 1);
    CHECK_EQ(detail::session_facts(*fake).schemas.size(), std::size_t{1});
    CHECK_EQ(detail::session_facts(*fake).unique_keys.size(), std::size_t{0});
    pool.clear_statement_caches();
    {
        auto lease = pool.acquire();
        CHECK(&*lease == fake);
        CHECK_EQ(detail::session_facts(*fake).schemas.size(), std::size_t{0});
    }
}

TEST(core, a_pool_keeping_sessions_empties_the_others_caches_after_ddl) {
    Ledger         ledger;
    ConnectionPool pool = keeping_pool(ledger);

    FakeConnection* ddl   = nullptr;
    FakeConnection* other = nullptr;
    {
        auto a = pool.acquire();
        auto b = pool.acquire();
        (void)a->prepare_cached("SELECT 1");
        (void)b->prepare_cached("SELECT 1");
        ddl   = static_cast<FakeConnection*>(&*a);
        other = static_cast<FakeConnection*>(&*b);

        ddl->ran("ALTER TABLE t RENAME COLUMN a TO b");
        CHECK_EQ(ddl->cached_statements(), std::size_t{0});
        (void)a->prepare_cached("SELECT 1");
        // Held, the other lease keeps what it has until it is taken again.
        CHECK_EQ(other->cached_statements(), std::size_t{1});
    }
    {
        auto x = pool.acquire();
        auto y = pool.acquire();
        CHECK_EQ(ledger.opened.load(), 2);
        // The other connection is emptied at its checkout; the one that ran
        // the DDL, which emptied its own then, keeps what it cached since.
        CHECK_EQ(other->cached_statements(), std::size_t{0});
        CHECK_EQ(ddl->cached_statements(), std::size_t{1});
    }
    {
        // Once caught up, neither is emptied again.
        (void)both_cached(pool);
        auto x = pool.acquire();
        auto y = pool.acquire();
        CHECK_EQ(other->cached_statements(), std::size_t{1});
        CHECK_EQ(ddl->cached_statements(), std::size_t{1});
    }
}

TEST(core, a_pool_keeping_sessions_keeps_the_caches_without_ddl) {
    Ledger         ledger;
    ConnectionPool pool = keeping_pool(ledger);

    const auto [first, second] = both_cached(pool);
    {
        auto lease = pool.acquire();
        auto fake  = static_cast<FakeConnection*>(&*lease);
        fake->ran("INSERT INTO t VALUES (1)");
        // A USE changes this session alone, and empties this cache alone.
        fake->ran("USE other");
        CHECK_EQ(fake->cached_statements(), std::size_t{0});
    }
    auto x = pool.acquire();
    auto y = pool.acquire();
    CHECK_EQ(first->cached_statements() + second->cached_statements(), std::size_t{1});
}

TEST(core, clear_statement_caches_empties_every_connection_at_its_next_checkout) {
    Ledger         ledger;
    ConnectionPool pool = keeping_pool(ledger);

    FakeConnection* first  = nullptr;
    FakeConnection* second = nullptr;
    {
        // Idle and leased alike: these two are held while it is called.
        auto a = pool.acquire();
        auto b = pool.acquire();
        (void)a->prepare_cached("SELECT 1");
        (void)b->prepare_cached("SELECT 1");
        first  = static_cast<FakeConnection*>(&*a);
        second = static_cast<FakeConnection*>(&*b);
        pool.clear_statement_caches();
        CHECK_EQ(first->cached_statements(), std::size_t{1});
        CHECK_EQ(second->cached_statements(), std::size_t{1});
    }
    CHECK_EQ(pool.idle(), std::size_t{2});
    {
        auto x = pool.acquire();
        CHECK_EQ(x->cached_statements(), std::size_t{0});
        (void)x->prepare_cached("SELECT 1");
        auto y = pool.acquire();
        CHECK_EQ(y->cached_statements(), std::size_t{0});
    }
    {
        // Emptied once, not at every checkout after.
        auto x = pool.acquire();
        auto y = pool.acquire();
        CHECK_EQ(first->cached_statements() + second->cached_statements(), std::size_t{1});
    }

    pool.clear_statement_caches();
    auto x = pool.acquire();
    auto y = pool.acquire();
    CHECK_EQ(first->cached_statements() + second->cached_statements(), std::size_t{0});
}

TEST(core, ddl_through_two_leases_at_once_empties_each_connection_once) {
    // Either lease may come back first; neither order empties a cache twice.
    for (const bool first_back_first : {true, false}) {
        Ledger         ledger;
        ConnectionPool pool = keeping_pool(ledger);

        FakeConnection* first  = nullptr;
        FakeConnection* second = nullptr;
        {
            auto a = pool.acquire();
            auto b = pool.acquire();
            first  = static_cast<FakeConnection*>(&*a);
            second = static_cast<FakeConnection*>(&*b);
            first->ran("ALTER TABLE t ADD COLUMN x INT");
            second->ran("ALTER TABLE u ADD COLUMN y INT");
            (void)a->prepare_cached("SELECT 1");
            (void)b->prepare_cached("SELECT 1");
            if (first_back_first) {
                a.release();
                b.release();
            } else {
                b.release();
                a.release();
            }
        }
        {
            // The pool cannot tell which DDL each cached after, so both are emptied.
            auto x = pool.acquire();
            auto y = pool.acquire();
            CHECK_EQ(ledger.opened.load(), 2);
            CHECK_EQ(first->cached_statements(), std::size_t{0});
            CHECK_EQ(second->cached_statements(), std::size_t{0});
        }
        {
            (void)both_cached(pool);
            auto x = pool.acquire();
            auto y = pool.acquire();
            CHECK_EQ(first->cached_statements(), std::size_t{1});
            CHECK_EQ(second->cached_statements(), std::size_t{1});
        }
    }
}

TEST(core, ddl_the_factory_runs_on_opening_empties_the_others_caches) {
    Ledger      ledger;
    PoolOptions options;
    options.max_size                       = 2;
    options.reset_session_on_return        = false;
    options.statement_cache.max_statements = 4;
    int            made = 0;
    ConnectionPool pool(
        [&] {
            auto fake        = std::make_unique<FakeConnection>(ledger);
            fake->preparable = true;
            // The second connection makes sure of its table as it opens.
            if (++made == 2) {
                fake->ran("CREATE TABLE IF NOT EXISTS t (id INT)");
            }
            return fake;
        },
        options);

    FakeConnection* first  = nullptr;
    FakeConnection* second = nullptr;
    {
        auto a = pool.acquire();
        (void)a->prepare_cached("SELECT 1");
        first  = static_cast<FakeConnection*>(&*a);
        auto b = pool.acquire();
        second = static_cast<FakeConnection*>(&*b);
        CHECK_EQ(second->schema_changes_seen(), std::uint64_t{1});
        (void)b->prepare_cached("SELECT 1");
    }
    {
        // The first cached before the factory's DDL and is emptied; the new
        // one, caught up as it opened, keeps what it cached since.
        auto x = pool.acquire();
        auto y = pool.acquire();
        CHECK_EQ(ledger.opened.load(), 2);
        CHECK_EQ(first->cached_statements(), std::size_t{0});
        CHECK_EQ(second->cached_statements(), std::size_t{1});
    }
    {
        (void)both_cached(pool);
        auto x = pool.acquire();
        auto y = pool.acquire();
        CHECK_EQ(first->cached_statements(), std::size_t{1});
        CHECK_EQ(second->cached_statements(), std::size_t{1});
    }
}
