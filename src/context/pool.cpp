#include <schemata/context/pool.h>

#include <condition_variable>
#include <format>
#include <exception>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <schemata/core/error.h>

namespace schemata {

/// Everything the pool and its outstanding leases share.
///
/// Held by shared_ptr so a lease can outlive the pool. That is not a
/// convenience: a lease is usually a local inside a worker, and a pool torn
/// down during shutdown while one is still in scope would otherwise have the
/// lease's destructor write through a dangling pointer -- at exactly the
/// moment nobody is watching.
struct ConnectionPool::Lease::State {
    ConnectionFactory factory;
    PoolOptions       options;

    mutable std::mutex      mutex;
    std::condition_variable available;

    struct Idle {
        std::unique_ptr<driver::Connection>   connection;
        std::chrono::steady_clock::time_point returned_at;
    };

    std::vector<Idle> idle;

    /// Leased out plus idle. The cap applies to both together, because an
    /// idle connection is still a connection the server is holding open.
    std::size_t total = 0;

    /// When the factory last failed, and what it said, for `connect_backoff`.
    std::chrono::steady_clock::time_point failed_at{};
    std::string                           failure;

    /// Set once the pool object itself is gone.
    ///
    /// The state outlives the pool whenever anything still references it, so
    /// "the pool is destroyed" is not something a waiter can otherwise tell.
    /// Returning a lease into a closed pool is fine and documented; taking a
    /// new one out of it is not, and a thread already blocked waiting for one
    /// has to be told rather than left to time out.
    bool closed = false;

    /// Drop idle connections that have been sitting longer than max_idle,
    /// keeping min_size of them however long they have been quiet.
    void evict_expired() {
        const auto now = std::chrono::steady_clock::now();
        for (std::size_t i = idle.size(); i > 0 && idle.size() > options.min_size; --i) {
            const auto& entry = idle[i - 1];
            if (now - entry.returned_at < options.max_idle) {
                continue;
            }
            idle.erase(idle.begin() + static_cast<std::ptrdiff_t>(i - 1));
            --total;
        }
    }
};

// ---------------------------------------------------------------------------
// Lease
// ---------------------------------------------------------------------------

ConnectionPool::Lease::Lease(std::shared_ptr<State>              state,
                             std::unique_ptr<driver::Connection> connection)
    : state_(std::move(state)), connection_(std::move(connection)) {}

ConnectionPool::Lease::Lease(Lease&& other) noexcept
    : state_(std::move(other.state_)),
      connection_(std::move(other.connection_)),
      poisoned_(other.poisoned_) {
    other.poisoned_ = false;
}

ConnectionPool::Lease& ConnectionPool::Lease::operator=(Lease&& other) noexcept {
    if (this != &other) {
        release();
        state_          = std::move(other.state_);
        connection_     = std::move(other.connection_);
        poisoned_       = other.poisoned_;
        other.poisoned_ = false;
    }
    return *this;
}

ConnectionPool::Lease::~Lease() {
    release();
}

void ConnectionPool::Lease::discard() {
    poisoned_ = true;
    release();
}

void ConnectionPool::Lease::release() {
    if (!state_) {
        connection_.reset();
        return;
    }

    auto state    = std::move(state_);
    auto owned    = std::move(connection_);
    bool poisoned = std::exchange(poisoned_, false);

    // This lease's session goes no further than this lease. A transaction left
    // open would otherwise be joined by the next borrower without a word --
    // its saves report success and are never committed, and ensure_schema()
    // tells it about "a transaction you opened" that it never opened -- and
    // the rest of the session is no better: an autocommit somebody switched
    // off, a temporary table, a user variable, a session sql_mode. Shed here,
    // with the lock not yet taken because it talks to the server, and a
    // connection that cannot be cleaned is in no state to hand to anybody, so
    // it is closed instead.
    if (owned != nullptr && !poisoned) {
        try {
            if (state->options.reset_session_on_return) {
                owned->reset_session();
            } else {
                owned->reset_transaction();
            }
        } catch (...) {
            poisoned = true;
        }
    }

    {
        std::lock_guard<std::mutex> lock(state->mutex);
        if (owned == nullptr) {
            return;
        }
        if (poisoned) {
            // Closed rather than returned: whatever went wrong on it, the
            // connection's state is no longer known, and handing it to the
            // next caller would spread the problem.
            --state->total;
            owned.reset();
        } else {
            state->idle.push_back({std::move(owned), std::chrono::steady_clock::now()});
        }
    }

    // Notified outside the lock so the woken thread does not immediately
    // block on the mutex this one still holds.
    state->available.notify_one();
}

// ---------------------------------------------------------------------------
// ConnectionPool
// ---------------------------------------------------------------------------

ConnectionPool::ConnectionPool(ConnectionFactory factory, PoolOptions options)
    : state_(std::make_shared<Lease::State>()) {
    if (!factory) {
        throw connection_error("schemata: the connection pool needs a factory",
                               Dialect::sqlite, 0);
    }
    if (options.max_size == 0) {
        throw connection_error("schemata: the connection pool needs a max_size of at least 1",
                               Dialect::sqlite, 0);
    }
    options.min_size = options.min_size > options.max_size ? options.max_size : options.min_size;

    state_->factory = std::move(factory);
    state_->options = options;
}

ConnectionPool::~ConnectionPool() {
    // A waiter holds no lease, so it is the one participant "the leases keep
    // the shared state alive" does not cover. acquire() takes its own
    // reference for exactly that reason, which keeps the state alive under a
    // blocked thread; this tells that thread the pool is gone so it fails
    // with something true instead of blocking out its whole checkout_timeout
    // against a pool that no longer exists.
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->closed = true;
    }
    state_->available.notify_all();
}

ConnectionPool::Lease ConnectionPool::acquire() {
    // Held for the duration, so the state survives the pool being destroyed
    // while this thread is blocked below. Reading the member across the wait
    // would dereference the pool itself, which by then may be gone -- and the
    // mutex the wait reacquires along with it.
    const std::shared_ptr<Lease::State> state = state_;

    std::unique_lock<std::mutex> lock(state->mutex);

    const auto deadline = std::chrono::steady_clock::now() + state->options.checkout_timeout;

    for (;;) {
        if (state->closed) {
            throw connection_error(
                "schemata: the connection pool was destroyed while this thread was waiting "
                "for a connection. A pool has to outlive every thread that acquires from it.",
                Dialect::sqlite, 0);
        }

        state->evict_expired();

        // Prefer a connection that is already open, newest first: the one
        // returned most recently is the least likely to have been closed by
        // the server behind our back.
        while (!state->idle.empty()) {
            auto entry = std::move(state->idle.back());
            state->idle.pop_back();

            // Validated with the lock released, since is_alive() may talk to
            // the server and must not stall every other thread -- unless it
            // came back too recently to be worth the round trip.
            const bool recent = std::chrono::steady_clock::now() - entry.returned_at <
                                state->options.validate_after;
            lock.unlock();
            const bool alive = recent || entry.connection->is_alive();
            if (alive) {
                entry.connection->evict_idle_statements();
            }
            lock.lock();

            if (alive) {
                return Lease(state, std::move(entry.connection));
            }
            // Dead: the server hung up while it was idle, which MySQL does
            // after wait_timeout without telling anyone. Drop it and look
            // for another.
            entry.connection.reset();
            --state->total;
        }

        if (state->total < state->options.max_size) {
            if (state->options.connect_backoff.count() > 0 && !state->failure.empty()) {
                const auto since = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - state->failed_at);
                if (since < state->options.connect_backoff) {
                    throw connection_error(
                        std::format("schemata: not connecting: the last attempt failed {} ms ago "
                                    "and PoolOptions::connect_backoff is {} ms. It said: {}",
                                    since.count(), state->options.connect_backoff.count(),
                                    state->failure),
                        Dialect::sqlite, 0);
                }
            }

            // Reserve the slot before releasing the lock, so two threads
            // cannot both decide there is room for the last connection.
            ++state->total;
            lock.unlock();

            std::unique_ptr<driver::Connection> opened;
            try {
                opened = state->factory();
            } catch (const std::exception& e) {
                lock.lock();
                --state->total;
                state->failed_at = std::chrono::steady_clock::now();
                state->failure   = e.what();
                lock.unlock();
                state->available.notify_one();
                throw;
            } catch (...) {
                lock.lock();
                --state->total;
                state->failed_at = std::chrono::steady_clock::now();
                state->failure   = "an exception that is not a std::exception";
                lock.unlock();
                state->available.notify_one();
                throw;
            }

            if (opened == nullptr) {
                lock.lock();
                --state->total;
                lock.unlock();
                state->available.notify_one();
                throw connection_error("schemata: the connection factory returned nothing",
                                       Dialect::sqlite, 0);
            }
            {
                const std::lock_guard<std::mutex> relock(state->mutex);
                state->failure.clear();
            }
            opened->set_statement_cache(state->options.statement_cache);
            return Lease(state, std::move(opened));
        }

        if (state->available.wait_until(lock, deadline) == std::cv_status::timeout &&
            state->idle.empty() && state->total >= state->options.max_size) {
            throw connection_error(
                std::format("schemata: no connection came free within {} ms; the pool is at "
                            "its limit of {}. Either the work outlives its lease or the "
                            "pool is too small.",
                            state->options.checkout_timeout.count(),
                            state->options.max_size),
                Dialect::sqlite, 0);
        }
    }
}

std::size_t ConnectionPool::idle() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->idle.size();
}

std::size_t ConnectionPool::in_use() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->total - state_->idle.size();
}

void ConnectionPool::close_idle() {
    std::lock_guard<std::mutex> lock(state_->mutex);
    state_->total -= state_->idle.size();
    state_->idle.clear();
}

} // namespace schemata
