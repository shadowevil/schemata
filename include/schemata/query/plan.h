#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <schemata/model/model.h>
#include <schemata/sql/dialect.h>
#include <schemata/sql/expr.h>

namespace schemata {

/// One ORDER BY term.
struct Ordering {
    MemberKey member;
    bool      descending = false;
};

/// Order ascending by a mapped member.
template <typename C, typename M>
[[nodiscard]] Ordering asc(M C::*ptr) {
    return Ordering{member_key(ptr), false};
}

template <typename C, typename M>
[[nodiscard]] Ordering desc(M C::*ptr) {
    return Ordering{member_key(ptr), true};
}

/// Everything about a query that does not depend on the entity type.
///
/// `Query<T>` is a thin typed shell over this, so the SQL building, the
/// member resolution and the dialect handling are compiled once rather than
/// once per entity -- and are testable without naming an entity type at all.
class QueryPlan {
public:
    QueryPlan(const Model& model, const Table& table, Dialect dialect);

    /// Narrow the result. Repeated calls are combined with AND, so a filter
    /// can be built up in a loop.
    void filter(const Predicate& predicate);

    void order(Ordering term);
    void limit(std::int64_t rows);
    void offset(std::int64_t rows);

    /// `SELECT <every mapped column> FROM <table> ...`
    ///
    /// Columns are named explicitly and in the model's declaration order, so
    /// the materialiser reads them positionally without a second lookup and
    /// a column added to the table out of band cannot shift the mapping.
    [[nodiscard]] SqlFragment select_sql() const;

    /// `SELECT COUNT(*) ...` over the same filter, ignoring order and paging.
    [[nodiscard]] SqlFragment count_sql() const;

    /// `DELETE FROM <table> ...` over the same filter.
    [[nodiscard]] SqlFragment delete_sql() const;

    [[nodiscard]] const Table& table() const noexcept { return *table_; }
    [[nodiscard]] const Model& model() const noexcept { return *model_; }

private:
    [[nodiscard]] std::string        qualified(const MemberKey& member) const;
    [[nodiscard]] ColumnResolver     resolver() const;
    void                             append_where(SqlFragment& out) const;
    void                             append_order(SqlFragment& out) const;
    void                             append_paging(SqlFragment& out) const;

    const Model*                model_;
    const Table*                table_;
    Dialect                     dialect_;
    Predicate                   predicate_;
    std::vector<Ordering>       orderings_;
    std::optional<std::int64_t> limit_;
    std::optional<std::int64_t> offset_;
};

} // namespace schemata
