#pragma once

#include <schemata/model/model.h>
#include <schemata/schema/snapshot.h>

namespace schemata::detail {

/// Whether changing `live` into `wanted` changes what a foreign key on either
/// side of the column requires the two sides to agree on: the type,
/// signedness, length, precision, collation or identity -- anything but
/// nullability and the on-update clause.
///
/// The differ's own test for lifting a key around a column change, shared so
/// that `ensure_schema()` can refuse a change under a key it cannot lift: one
/// held by another schema.
[[nodiscard]] bool retypes_column(const Column& wanted, const SnapshotColumn& live,
                                  const Collations& aliases, Dialect dialect);

} // namespace schemata::detail
