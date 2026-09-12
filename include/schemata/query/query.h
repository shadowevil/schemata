#pragma once

#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/driver/driver.h>
#include <schemata/model/model.h>
#include <schemata/query/materialise.h>
#include <schemata/query/plan.h>
#include <schemata/sql/expr.h>

namespace schemata {

/// Bind a fragment's parameters to a prepared statement, in order.
void bind_params(driver::Statement& stmt, const std::vector<Value>& params);

/// Fill the navigations named by `includes` on already-materialised entities.
///
/// Not a template: it works entirely through the type-erased accessors the
/// model records, so the second query is compiled once for the program
/// rather than once per entity type.
void load_included(driver::Connection& connection, const Model& model, const Table& table,
                   const std::vector<MemberKey>& includes,
                   const std::vector<void*>&     entities);

/// A query over one entity type.
///
/// Deliberately thin: every method forwards to `QueryPlan`, which is not a
/// template, so the SQL building is compiled once for the whole program
/// rather than once per entity. What this layer adds is the entity type --
/// enough to materialise rows and to make `col(&User::email) == 5` a compile
/// error.
///
/// Execution is eager (D3). `to_vector()` runs the statement and returns
/// rows; there is no deferred iterator, no identity map and no lazy loading,
/// so the SQL that runs is predictable from reading the call site.
template <typename T>
class Query {
public:
    Query(driver::Connection& connection, const Model& model)
        : connection_(&connection), plan_(make_plan(connection, model)) {}

    /// Narrow the result. Repeated calls are combined with AND.
    Query& where(const Predicate& predicate) {
        plan_.filter(predicate);
        return *this;
    }

    Query& order_by(Ordering term) {
        plan_.order(term);
        return *this;
    }

    /// Order ascending by a member, for the common case.
    template <typename C, typename M>
    Query& order_by(M C::*ptr) {
        plan_.order(Ordering{member_key(ptr), false});
        return *this;
    }

    /// Also load a related entity, in a second statement.
    ///
    /// Two queries rather than a join (D3). A join would repeat every parent
    /// once per child, leaving the materialiser to collapse the duplicates
    /// and the caller to pay for the wide columns again on every row; with
    /// two children navigations it would multiply them together. Instead the
    /// parents are read, their keys collected, and the related rows fetched
    /// with a single `IN` -- two statements whatever the fan-out, and both
    /// of them plain enough to recognise in a slow query log.
    ///
    /// Including the same navigation twice replaces what it held rather than
    /// appending to it.
    template <typename M>
    Query& include(M T::*ptr) {
        const MemberKey key = member_key(ptr);
        if (plan_.table().find_navigation(key) == nullptr) {
            // Checked here rather than when the query runs, so the message
            // arrives at the include() that is wrong.
            throw query_build_error(std::format(
                "schemata: include() names a member of '{}' that describe() does not "
                "declare as a navigation; add has_many() or has_one() for it",
                plan_.table().name));
        }
        includes_.push_back(key);
        return *this;
    }

    /// At most `rows` rows.
    Query& take(std::int64_t rows) {
        plan_.limit(rows);
        return *this;
    }

    /// Skip `rows` rows. Paging without an order is not deterministic on
    /// either engine, so pair it with `order_by`.
    Query& skip(std::int64_t rows) {
        plan_.offset(rows);
        return *this;
    }

    [[nodiscard]] std::vector<T> to_vector() const {
        const auto fragment = plan_.select_sql();

        std::vector<T> rows;
        {
            // Scoped so the statement is closed before any include() runs
            // its own. Both drivers buffer a result set, so overlapping
            // statements would work -- but not having to rely on that keeps
            // the two engines doing the same thing.
            auto stmt = connection_->prepare(fragment.text);
            bind_params(*stmt, fragment.params);

            while (stmt->step()) {
                T entity{};
                materialise(plan_.table(), *stmt, &entity);
                rows.push_back(std::move(entity));
            }
        }

        if (!includes_.empty() && !rows.empty()) {
            std::vector<void*> entities;
            entities.reserve(rows.size());
            for (T& row : rows) {
                entities.push_back(&row);
            }
            load_included(*connection_, plan_.model(), plan_.table(), includes_, entities);
        }
        return rows;
    }

    /// The first matching row, or nothing.
    ///
    /// Spelled as an optional rather than as a throwing accessor because a
    /// row that is not there is an ordinary outcome, not a fault (D11).
    [[nodiscard]] std::optional<T> first() const {
        Query copy = *this;
        copy.take(1);
        auto rows = copy.to_vector();
        if (rows.empty()) {
            return std::nullopt;
        }
        return std::move(rows.front());
    }

    /// How many rows match, ignoring take() and skip().
    [[nodiscard]] std::int64_t count() const {
        const auto fragment = plan_.count_sql();
        auto       stmt     = connection_->prepare(fragment.text);
        bind_params(*stmt, fragment.params);
        if (!stmt->step()) {
            return 0;
        }
        return stmt->get_int64(0);
    }

    /// Whether anything matches.
    ///
    /// Drops any `include()` first: the answer is a bool, and loading the
    /// related rows of the one entity it looks at would be a statement per
    /// navigation spent on something nobody is going to read.
    [[nodiscard]] bool any() const {
        Query copy = *this;
        copy.includes_.clear();
        return copy.first().has_value();
    }

    /// Delete every matching row, returning how many went.
    ///
    /// A query with no filter deletes the whole table, which is what the
    /// call says, so it is not refused -- but it is worth reading twice.
    ///
    /// `take()` and `skip()` are refused rather than ignored: SQLite cannot
    /// express a limited DELETE, so honouring them would mean the same code
    /// deleting ten rows on one engine and all of them on the other. To
    /// delete a bounded set, select it first and delete by key.
    ///
    /// `order_by()` is accepted and does nothing. Without a bound it changes
    /// nothing about which rows match, so there is nothing to refuse -- and
    /// refusing it would break the ordinary shape of building one query and
    /// both reading from it and deleting through it.
    std::int64_t remove() {
        const auto fragment = plan_.delete_sql();
        auto       stmt     = connection_->prepare(fragment.text);
        bind_params(*stmt, fragment.params);
        (void)stmt->step();
        return connection_->affected_rows();
    }

    /// The SQL this query would run, without running it.
    ///
    /// The seam the emitter tests use, and the one to reach for when a query
    /// does something unexpected.
    [[nodiscard]] SqlFragment to_sql() const { return plan_.select_sql(); }

private:
    static QueryPlan make_plan(driver::Connection& connection, const Model& model) {
        const Table* table = model.find<T>();
        if (table == nullptr) {
            throw query_build_error(
                "schemata: this entity is not registered in the model; call add<T>() first");
        }
        return QueryPlan(model, *table, connection.dialect());
    }

    driver::Connection*    connection_;
    QueryPlan              plan_;
    std::vector<MemberKey> includes_;
};

/// Start a query.
///
/// A free function alongside `Context::query<T>()`, which is the same thing
/// with the connection and the model already in hand.
///
/// **Lifetime.** The returned `Query` keeps a pointer to both arguments and
/// copies neither. Chaining straight through to `to_vector()` in one
/// expression is always safe -- a temporary model lives to the end of it --
/// but a `Query` kept in a variable needs a model and a connection that
/// outlive it. `Context` is the way not to have to think about that.
template <typename T>
[[nodiscard]] Query<T> from(driver::Connection& connection, const Model& model) {
    return Query<T>(connection, model);
}

} // namespace schemata
