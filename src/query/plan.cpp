#include <schemata/query/plan.h>

#include <format>
#include <limits>

#include <schemata/core/error.h>
#include <schemata/core/identifier.h>

namespace schemata {

QueryPlan::QueryPlan(const Model& model, const Table& table, Dialect dialect)
    : model_(&model), table_(&table), dialect_(dialect) {}

void QueryPlan::filter(const Predicate& predicate) {
    predicate_ = predicate_ && predicate;
}

void QueryPlan::order(Ordering term) {
    orderings_.push_back(term);
}

void QueryPlan::limit(std::int64_t rows) {
    limit_ = rows < 0 ? 0 : rows;
}

void QueryPlan::offset(std::int64_t rows) {
    offset_ = rows < 0 ? 0 : rows;
}

std::string QueryPlan::qualified(const MemberKey& member) const {
    // Search the whole model rather than just this query's table, so that a
    // predicate naming a member of a different entity gets a message saying
    // which entity it belongs to instead of a bare "not found".
    const Table* owner = model_->find(member.entity);
    if (owner == nullptr) {
        throw query_build_error(
            "schemata: a predicate names an entity that is not registered in the model");
    }
    const Column* column = owner->find_member(member);
    if (column == nullptr) {
        throw query_build_error(std::format(
            "schemata: a predicate names a member of '{}' that describe() does not map",
            owner->name));
    }
    if (owner != table_) {
        throw query_build_error(std::format(
            "schemata: a predicate names '{}.{}', but the query is over '{}'; "
            "only columns of the queried entity can be filtered on",
            owner->name, column->name, table_->name));
    }
    return quote_identifier(owner->name, dialect_) + "." +
           quote_identifier(column->name, dialect_);
}

ColumnResolver QueryPlan::resolver() const {
    return [this](const MemberKey& member) { return qualified(member); };
}

void QueryPlan::append_where(SqlFragment& out) const {
    if (predicate_.empty()) {
        return;
    }
    const auto where = emit_expr(*predicate_.node(), dialect_, resolver());
    out.text += " WHERE ";
    out.text += where.text;
    out.params.insert(out.params.end(), where.params.begin(), where.params.end());
}

void QueryPlan::append_order(SqlFragment& out) const {
    if (orderings_.empty()) {
        return;
    }
    out.text += " ORDER BY ";
    for (std::size_t i = 0; i < orderings_.size(); ++i) {
        if (i != 0) {
            out.text += ", ";
        }
        out.text += qualified(orderings_[i].member);
        out.text += orderings_[i].descending ? " DESC" : " ASC";
    }
}

void QueryPlan::append_paging(SqlFragment& out) const {
    if (!limit_ && !offset_) {
        return;
    }

    // Both engines take LIMIT before OFFSET and accept a placeholder for
    // each, so the counts are bound like any other value rather than
    // interpolated. Neither accepts a bare OFFSET, so skipping without
    // taking has to name a limit that will not be reached.
    out.text += " LIMIT ?";
    out.params.emplace_back(limit_.value_or(std::numeric_limits<std::int64_t>::max()));

    if (offset_) {
        out.text += " OFFSET ?";
        out.params.emplace_back(*offset_);
    }
}

SqlFragment QueryPlan::select_sql() const {
    SqlFragment out;
    out.text = "SELECT ";

    for (std::size_t i = 0; i < table_->columns.size(); ++i) {
        if (i != 0) {
            out.text += ", ";
        }
        out.text += quote_identifier(table_->name, dialect_) + "." +
                    quote_identifier(table_->columns[i].name, dialect_);
    }

    out.text += " FROM ";
    out.text += quote_identifier(table_->name, dialect_);

    append_where(out);
    append_order(out);
    append_paging(out);
    return out;
}

SqlFragment QueryPlan::count_sql() const {
    // Order and paging are deliberately dropped: they change which rows are
    // returned, not how many match, and LIMIT would silently cap the count.
    SqlFragment out;
    out.text = "SELECT COUNT(*) FROM " + quote_identifier(table_->name, dialect_);
    append_where(out);
    return out;
}

SqlFragment QueryPlan::delete_sql() const {
    if (limit_ || offset_) {
        // Refused rather than ignored. Silently dropping the bound would
        // delete the whole matching set from a call that reads as though it
        // deletes ten rows, and `to_sql()` -- the documented way to check --
        // would show a LIMIT the DELETE never carried.
        //
        // Honouring it is not available either: MySQL accepts
        // DELETE ... LIMIT, a stock SQLite build does not, so supporting it
        // would mean the same code doing different things on the two
        // engines.
        throw query_build_error(
            "schemata: take() and skip() do not apply to remove(); SQLite cannot express a "
            "limited DELETE, so it would mean something different on each engine. Select "
            "the rows first and delete them by key.");
    }

    SqlFragment out;
    out.text = "DELETE FROM " + quote_identifier(table_->name, dialect_);
    append_where(out);
    return out;
}

} // namespace schemata
