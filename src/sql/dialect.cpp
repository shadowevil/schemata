#include <schemata/sql/dialect.h>

#include <cstddef>
#include <cstdint>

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
ServerVersion parse_server_version(std::string_view reported) {
    ServerVersion version;

    std::size_t at = 0;
    for (int* part : {&version.major, &version.minor, &version.patch}) {
        std::int64_t value = 0;
        std::size_t  digits = 0;
        while (at < reported.size() && reported[at] >= '0' && reported[at] <= '9') {
            // Saturate rather than wrap. A version number this long is not a
            // version number, and comparing a wrapped one would gate the
            // wrong way round.
            if (value < 1'000'000) {
                value = value * 10 + (reported[at] - '0');
            }
            ++at;
            ++digits;
        }
        if (digits == 0) {
            break;
        }
        *part = static_cast<int>(value);

        if (at < reported.size() && reported[at] == '.') {
            ++at;
            continue;
        }
        break;
    }

    return version;
}

} // namespace schemata
