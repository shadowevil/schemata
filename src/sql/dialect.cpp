#include <schemata/sql/dialect.h>

// Dialect is entirely constexpr, so this translation unit exists to prove
// the header compiles standalone and to pin the invariants the rest of the
// SQL layer assumes. If a dialect is added without updating the delimiter
// or family predicates, this fails at build time rather than producing
// mis-quoted SQL at runtime.

namespace schemata {
namespace {

static_assert(identifier_delimiter(Dialect::mysql) == '`');
static_assert(identifier_delimiter(Dialect::mariadb) == '`');
static_assert(identifier_delimiter(Dialect::sqlite) == '"');

static_assert(is_mysql_family(Dialect::mysql));
static_assert(is_mysql_family(Dialect::mariadb));
static_assert(!is_mysql_family(Dialect::sqlite));

static_assert(to_string(Dialect::sqlite) == "sqlite");
static_assert(to_string(Dialect::mysql) == "mysql");
static_assert(to_string(Dialect::mariadb) == "mariadb");

} // namespace
} // namespace schemata
