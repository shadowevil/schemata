#pragma once

#include <concepts>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include <schemata/core/converter.h>
#include <schemata/core/value.h>
#include <schemata/model/model.h>
#include <schemata/sql/dialect.h>

namespace schemata {

/// Predicate expressions and the SQL they lower to.
///
/// Per D1 the typed layer is exactly one template deep: `col(&User::email)`
/// is typed, so comparing it against the wrong kind of value is a compile
/// error, and the comparison operators immediately produce an untyped
/// runtime node. Everything past that point -- `&&`, `||`, the emitter, the
/// query builder -- works on plain runtime values, so the templates never
/// nest and the diagnostics stay short.
///
/// Values never reach the SQL text. Every comparand becomes a bound
/// parameter, which makes sanitisation a property of the design rather than
/// a rule to remember.

enum class BinaryOp {
    eq,
    ne,
    lt,
    le,
    gt,
    ge,
    like,
    and_,
    or_,
};

enum class UnaryOp {
    not_,
    is_null,
    is_not_null,
};

[[nodiscard]] std::string_view to_string(BinaryOp op) noexcept;
[[nodiscard]] std::string_view to_string(UnaryOp op) noexcept;

struct ExprNode;

/// Shared because predicates are copied freely -- combined, stored on a
/// query, reused across runs -- and the nodes are immutable once built.
using ExprPtr = std::shared_ptr<const ExprNode>;

/// A reference to a mapped member.
///
/// Carries the `MemberKey` rather than a column name, because `col()` has no
/// model to consult. Resolution to a name happens at emit time, which is
/// also what lets one predicate be emitted against more than one dialect.
struct ColumnRef {
    MemberKey member;
};

/// A bound parameter. There is deliberately no literal node.
struct Literal {
    Value value;
};

struct Binary {
    BinaryOp op = BinaryOp::eq;
    ExprPtr  lhs;
    ExprPtr  rhs;
};

struct Unary {
    UnaryOp op = UnaryOp::not_;
    ExprPtr operand;
};

/// `IN` and `NOT IN` over a fixed list of values.
///
/// An empty list is legal here and emits a constant instead of `IN ()`,
/// which is a syntax error on both engines.
struct InList {
    ExprPtr            operand;
    std::vector<Value> values;
    bool               negated = false;
};

struct ExprNode {
    std::variant<ColumnRef, Literal, Binary, Unary, InList> node;
};

// ---------------------------------------------------------------------------
// Emission
// ---------------------------------------------------------------------------

/// SQL text plus the parameters to bind, in order.
struct SqlFragment {
    std::string        text;
    std::vector<Value> params;
};

/// How a member becomes a column reference in the emitted SQL.
///
/// Taking a callback rather than a `Model` keeps the emitter free of the
/// model layer, so every operator, precedence rule and quoting decision is
/// testable with a two-line resolver: no database, no entity types, no
/// `describe()`.
using ColumnResolver = std::function<std::string(const MemberKey&)>;

/// Lower an expression tree to SQL.
///
/// Parentheses are added only where precedence requires them, so the output
/// is readable in a test expectation and in a log.
[[nodiscard]] SqlFragment emit_expr(const ExprNode&       expr,
                                    Dialect               dialect,
                                    const ColumnResolver& resolve);

// ---------------------------------------------------------------------------
// The typed layer
// ---------------------------------------------------------------------------

namespace detail {

template <typename T>
struct query_operand {
    using type = T;
};

template <typename T>
struct query_operand<std::optional<T>> {
    using type = T;
};

} // namespace detail

/// What a column compares against: `std::optional<T>` compares against `T`.
template <typename T>
using query_operand_t = typename detail::query_operand<T>::type;

/// Satisfied when `Given` may be compared against a column holding `Wanted`.
///
/// Deliberately narrower than implicit conversion, because the conversions
/// C++ performs silently are exactly the ones that produce a query nobody
/// meant to write: `active == 5` would otherwise compile and compare a
/// boolean column against `true`, and a pointer would convert to `bool` just
/// as quietly. Numeric widening between non-boolean numbers is allowed,
/// since an integer literal compared against a `BIGINT` or a `DOUBLE` column
/// is ordinary and unambiguous.
template <typename Given, typename Wanted>
concept Comparand =
    std::same_as<std::remove_cvref_t<Given>, Wanted> ||
    (std::same_as<Wanted, std::string> && std::convertible_to<const Given&, std::string_view>) ||
    (std::integral<Wanted> && !std::same_as<Wanted, bool> &&
     std::integral<std::remove_cvref_t<Given>> &&
     !std::same_as<std::remove_cvref_t<Given>, bool>) ||
    (std::floating_point<Wanted> && std::is_arithmetic_v<std::remove_cvref_t<Given>> &&
     !std::same_as<std::remove_cvref_t<Given>, bool>);

namespace detail {

[[nodiscard]] inline ExprPtr make(ExprNode node) {
    return std::make_shared<const ExprNode>(std::move(node));
}

/// Convert a comparand to the column's own type before storing it.
///
/// The cast is what makes `email == "bob"` bind a string rather than a
/// pointer, and `id == 5` bind a 64-bit integer rather than an int.
template <typename Wanted, typename Given>
[[nodiscard]] Value operand_value(const Given& value) {
    return ValueConverter<Wanted>::to_value(static_cast<Wanted>(value));
}

} // namespace detail

/// A runtime predicate. Untyped on purpose: see the note at the top.
///
/// Combining predicates is a plain non-template operation, so an expression
/// of any size instantiates nothing.
class Predicate {
public:
    Predicate() = default;
    explicit Predicate(ExprPtr node) : node_(std::move(node)) {}

    [[nodiscard]] bool           empty() const noexcept { return node_ == nullptr; }
    [[nodiscard]] const ExprPtr& node() const noexcept { return node_; }

private:
    ExprPtr node_;
};

/// Combine two predicates.
///
/// An empty predicate is the identity, so a caller building a filter up
/// conditionally does not need a special case for "nothing selected yet".
[[nodiscard]] Predicate operator&&(const Predicate& lhs, const Predicate& rhs);
[[nodiscard]] Predicate operator||(const Predicate& lhs, const Predicate& rhs);
[[nodiscard]] Predicate operator!(const Predicate& operand);

/// A reference to one mapped member, carrying its type so that comparisons
/// against the wrong kind of value do not compile.
template <typename C, typename M>
class ColumnExpr {
public:
    using entity_type  = C;
    using member_type  = M;
    using operand_type = query_operand_t<M>;

    explicit ColumnExpr(M C::*ptr) : key_(member_key(ptr)) {}

    [[nodiscard]] const MemberKey& key() const noexcept { return key_; }
    [[nodiscard]] ExprPtr node() const { return detail::make(ExprNode{ColumnRef{key_}}); }

private:
    MemberKey key_;
};

/// Name a mapped member in a predicate.
template <typename C, typename M>
[[nodiscard]] ColumnExpr<C, M> col(M C::*ptr) {
    return ColumnExpr<C, M>(ptr);
}

// Each comparison gets two overloads: column against value, and column
// against column. Both collapse to the same runtime node.
#define SCHEMATA_COMPARISON(symbol, op)                                                       \
    template <typename C, typename M, typename V>                                             \
        requires Storable<M> && Comparand<V, query_operand_t<M>>                              \
    [[nodiscard]] Predicate operator symbol(ColumnExpr<C, M> column, const V& value) {        \
        return Predicate(detail::make(ExprNode{Binary{                                        \
            op, column.node(),                                                                \
            detail::make(ExprNode{                                                            \
                Literal{detail::operand_value<query_operand_t<M>>(value)}})}}));              \
    }                                                                                         \
                                                                                              \
    template <typename C, typename M, typename D, typename N>                                 \
        requires std::same_as<query_operand_t<M>, query_operand_t<N>>                         \
    [[nodiscard]] Predicate operator symbol(ColumnExpr<C, M> lhs, ColumnExpr<D, N> rhs) {     \
        return Predicate(detail::make(ExprNode{Binary{op, lhs.node(), rhs.node()}}));         \
    }

SCHEMATA_COMPARISON(==, BinaryOp::eq)
SCHEMATA_COMPARISON(!=, BinaryOp::ne)
SCHEMATA_COMPARISON(<, BinaryOp::lt)
SCHEMATA_COMPARISON(<=, BinaryOp::le)
SCHEMATA_COMPARISON(>, BinaryOp::gt)
SCHEMATA_COMPARISON(>=, BinaryOp::ge)

#undef SCHEMATA_COMPARISON

/// `LIKE`, with the pattern bound rather than interpolated.
///
/// Wildcards are the caller's to write. Schemata does not escape `%` or `_`
/// in the pattern, because a pattern with no wildcards is a literal match
/// and would be better spelled `==`.
template <typename C, typename M>
    requires std::same_as<query_operand_t<M>, std::string>
[[nodiscard]] Predicate like(ColumnExpr<C, M> column, std::string_view pattern) {
    return Predicate(detail::make(
        ExprNode{Binary{BinaryOp::like, column.node(),
                        detail::make(ExprNode{Literal{Value{std::string(pattern)}}})}}));
}

/// Null tests are allowed on any column, not only optional ones: an outer
/// join makes a non-nullable column null on the unmatched side.
template <typename C, typename M>
[[nodiscard]] Predicate is_null(ColumnExpr<C, M> column) {
    return Predicate(detail::make(ExprNode{Unary{UnaryOp::is_null, column.node()}}));
}

template <typename C, typename M>
[[nodiscard]] Predicate is_not_null(ColumnExpr<C, M> column) {
    return Predicate(detail::make(ExprNode{Unary{UnaryOp::is_not_null, column.node()}}));
}

namespace detail {

template <typename C, typename M, typename Range>
[[nodiscard]] Predicate in_range(ColumnExpr<C, M> column, const Range& values, bool negated) {
    InList list;
    list.operand = column.node();
    list.negated = negated;
    for (const auto& value : values) {
        list.values.push_back(operand_value<query_operand_t<M>>(value));
    }
    return Predicate(make(ExprNode{std::move(list)}));
}

} // namespace detail

/// `IN` over a list of values.
///
/// An empty list is not an error: it emits a constant false, which is what
/// the predicate means. Refusing it would push the special case onto every
/// caller filtering by a set that happens to be empty.
template <typename C, typename M, typename V>
    requires Comparand<V, query_operand_t<M>>
[[nodiscard]] Predicate in(ColumnExpr<C, M> column, std::initializer_list<V> values) {
    return detail::in_range(column, values, false);
}

template <typename C, typename M, typename V>
    requires Comparand<V, query_operand_t<M>>
[[nodiscard]] Predicate in(ColumnExpr<C, M> column, const std::vector<V>& values) {
    return detail::in_range(column, values, false);
}

template <typename C, typename M, typename V>
    requires Comparand<V, query_operand_t<M>>
[[nodiscard]] Predicate not_in(ColumnExpr<C, M> column, std::initializer_list<V> values) {
    return detail::in_range(column, values, true);
}

template <typename C, typename M, typename V>
    requires Comparand<V, query_operand_t<M>>
[[nodiscard]] Predicate not_in(ColumnExpr<C, M> column, const std::vector<V>& values) {
    return detail::in_range(column, values, true);
}

} // namespace schemata
