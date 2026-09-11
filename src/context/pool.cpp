#include <schemata/context/pool.h>

#include <condition_variable>
#include <format>
#include <mutex>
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

    auto state = std::move(state_);
    auto owned = std::move(connection_);
    const bool poisoned = std::exchange(poisoned_, false);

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

ConnectionPool::~ConnectionPool() = default;

ConnectionPool::Lease ConnectionPool::acquire() {
    std::unique_lock<std::mutex> lock(state_->mutex);

    const auto deadline = std::chrono::steady_clock::now() + state_->options.checkout_timeout;

    for (;;) {
        state_->evict_expired();

        // Prefer a connection that is already open, newest first: the one
        // returned most recently is the least likely to have been closed by
        // the server behind our back.
        while (!state_->idle.empty()) {
            auto entry = std::move(state_->idle.back());
            state_->idle.pop_back();

            // Validated with the lock released, since is_alive() may talk to
            // the server and must not stall every other thread.
            lock.unlock();
            const bool alive = entry.connection->is_alive();
            lock.lock();

            if (alive) {
                return Lease(state_, std::move(entry.connection));
            }
            // Dead: the server hung up while it was idle, which MySQL does
            // after wait_timeout without telling anyone. Drop it and look
            // for another.
            entry.connection.reset();
            --state_->total;
        }

        if (state_->total < state_->options.max_size) {
            // Reserve the slot before releasing the lock, so two threads
            // cannot both decide there is room for the last connection.
            ++state_->total;
            lock.unlock();

            std::unique_ptr<driver::Connection> opened;
            try {
                opened = state_->factory();
            } catch (...) {
                lock.lock();
                --state_->total;
                lock.unlock();
                state_->available.notify_one();
                throw;
            }

            if (opened == nullptr) {
                lock.lock();
                --state_->total;
                lock.unlock();
                state_->available.notify_one();
                throw connection_error("schemata: the connection factory returned nothing",
                                       Dialect::sqlite, 0);
            }
            return Lease(state_, std::move(opened));
        }

        if (state_->available.wait_until(lock, deadline) == std::cv_status::timeout &&
            state_->idle.empty() && state_->total >= state_->options.max_size) {
            throw connection_error(
                std::format("schemata: no connection came free within {} ms; the pool is at "
                            "its limit of {}. Either the work outlives its lease or the "
                            "pool is too small.",
                            state_->options.checkout_timeout.count(),
                            state_->options.max_size),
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
