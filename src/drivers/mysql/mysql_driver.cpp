// Driver for the MySQL family.
//
// Compiled twice: once into sch_mysql against Oracle's client library, once
// into sch_mariadb against MariaDB Connector/C. Both export the same mysql_*
// API, so the source is identical and only the linked library and the
// flavour define differ.

#if !defined(SCHEMATA_FLAVOUR_MYSQL) && !defined(SCHEMATA_FLAVOUR_MARIADB)
#  error "Build this file into sch_mysql or sch_mariadb, not directly."
#endif

#if defined(SCHEMATA_FLAVOUR_MARIADB)
#  include <schemata/mariadb.h>
#else
#  include <schemata/mysql.h>
#endif

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/identifier.h>

#include <mysql.h>

namespace schemata {
namespace {

// ---------------------------------------------------------------------------
// Error mapping
// ---------------------------------------------------------------------------

// Server error numbers, spelled out rather than relying on mysqld_error.h,
// whose contents differ between the two client packages.
constexpr unsigned kDupEntry             = 1062;  // ER_DUP_ENTRY
constexpr unsigned kDupEntryWithKeyName  = 1586;  // ER_DUP_ENTRY_WITH_KEY_NAME
constexpr unsigned kDupUnique            = 1169;  // ER_DUP_UNIQUE
constexpr unsigned kRowIsReferenced      = 1451;  // ER_ROW_IS_REFERENCED_2
constexpr unsigned kNoReferencedRow      = 1452;  // ER_NO_REFERENCED_ROW_2
constexpr unsigned kRowIsReferencedOld   = 1217;  // ER_ROW_IS_REFERENCED
constexpr unsigned kNoReferencedRowOld   = 1216;  // ER_NO_REFERENCED_ROW
constexpr unsigned kBadNull              = 1048;  // ER_BAD_NULL_ERROR
constexpr unsigned kNoDefaultForField    = 1364;  // ER_NO_DEFAULT_FOR_FIELD
constexpr unsigned kCheckConstraint      = 3819;  // ER_CHECK_CONSTRAINT_VIOLATED
constexpr unsigned kConstraintFailed     = 4025;  // MariaDB ER_CONSTRAINT_FAILED

constexpr unsigned kAccessDenied         = 1045;  // ER_ACCESS_DENIED_ERROR
constexpr unsigned kDbAccessDenied       = 1044;  // ER_DBACCESS_DENIED_ERROR
constexpr unsigned kUnknownDatabase      = 1049;  // ER_BAD_DB_ERROR
constexpr unsigned kCantConnect          = 2002;  // CR_CONNECTION_ERROR
constexpr unsigned kCantConnectHost      = 2003;  // CR_CONN_HOST_ERROR
constexpr unsigned kServerGone           = 2006;  // CR_SERVER_GONE_ERROR
constexpr unsigned kServerLost           = 2013;  // CR_SERVER_LOST

[[noreturn]] void raise(Dialect          dialect,
                        unsigned         code,
                        std::string_view sqlstate,
                        std::string_view message,
                        std::string_view context) {
    const auto what = std::format("schemata: {}: {} ({} {})",
                                  context,
                                  message,
                                  to_string(dialect),
                                  code);
    const std::string state(sqlstate);
    const int         native = static_cast<int>(code);

    switch (code) {
        case kDupEntry:
        case kDupEntryWithKeyName:
        case kDupUnique:
            throw unique_violation(what, dialect, native, state);

        case kRowIsReferenced:
        case kNoReferencedRow:
        case kRowIsReferencedOld:
        case kNoReferencedRowOld:
            throw foreign_key_violation(what, dialect, native, state);

        case kBadNull:
        case kNoDefaultForField:
            throw not_null_violation(what, dialect, native, state);

        case kCheckConstraint:
        case kConstraintFailed:
            throw check_violation(what, dialect, native, state);

        case kAccessDenied:
        case kDbAccessDenied:
        case kUnknownDatabase:
        case kCantConnect:
        case kCantConnectHost:
        case kServerGone:
        case kServerLost:
            throw connection_error(what, dialect, native, state);

        default:
            throw query_error(what, dialect, native, state);
    }
}

[[noreturn]] void raise_conn(MYSQL* handle, Dialect dialect, std::string_view context) {
    raise(dialect, mysql_errno(handle), mysql_sqlstate(handle), mysql_error(handle), context);
}

/// Whether this error ended the whole transaction, not just the statement.
///
/// InnoDB resolves a deadlock by rolling one session back entirely, and a
/// lock-wait timeout does the same wherever innodb_rollback_on_timeout is
/// set. The statement's own exception says what failed; this is what stops
/// the connection believing its transaction is still there afterwards, and a
/// later COMMIT succeeding having committed nothing.
///
/// Read from the error code rather than the client's status flags, which the
/// two client libraries do not expose the same way.
[[nodiscard]] bool ends_the_transaction(unsigned int code) noexcept {
    constexpr unsigned int deadlock          = 1213;
    constexpr unsigned int lock_wait_timeout = 1205;
    return code == deadlock || code == lock_wait_timeout;
}

[[noreturn]] void raise_stmt(MYSQL_STMT* stmt, Dialect dialect, std::string_view context) {
    raise(dialect, mysql_stmt_errno(stmt), mysql_stmt_sqlstate(stmt),
          mysql_stmt_error(stmt), context);
}

/// Which dialect a connected server actually speaks.
///
/// Decided from the server, never from the linked client library. MariaDB
/// Connector/C talks to MySQL servers and vice versa, and the DDL the two
/// accept genuinely differs, so trusting the link-time choice would emit the
/// wrong migrations for a perfectly working connection.
[[nodiscard]] Dialect detect_dialect(MYSQL* handle) noexcept {
    const char* info = mysql_get_server_info(handle);
    if (info == nullptr) {
        return Dialect::mysql;
    }
    // MariaDB puts its name in the version string, e.g. "10.11.6-MariaDB".
    return std::string_view{info}.find("MariaDB") != std::string_view::npos
               ? Dialect::mariadb
               : Dialect::mysql;
}

// ---------------------------------------------------------------------------
// Bind storage
// ---------------------------------------------------------------------------

/// Backing store for one bound parameter or fetched column.
///
/// MYSQL_BIND holds raw pointers into memory the caller owns, and the client
/// library reads and writes through them during execute and fetch. Every
/// slot therefore needs an address that stays valid for the statement's
/// lifetime, which is why these live in a vector that is sized once and
/// never resized.
struct Slot {
    // is_null and error are declared as one-byte types by both client
    // packages, but not the *same* one-byte type: MySQL 8 uses bool, MariaDB
    // uses my_bool (a char). Storing them as char and casting on assignment
    // works for either without a compile-time dependency on which is which.
    char              is_null = 0;
    char              error   = 0;
    unsigned long     length  = 0;
    std::int64_t      integer = 0;
    double            real    = 0.0;
    std::vector<char> buffer;
};

/// Read a floating-point value out of text the server sent.
///
/// Not `strtod`: that follows the host program's global C locale, where a
/// comma is the decimal separator -- and `12.34` parsed under one of those
/// stops at the point and silently becomes 12. A library has no business
/// depending on what its caller set that to.
///
/// Not `from_chars` either, whose floating-point overload is still missing
/// from some of the C++20 standard libraries this targets. A stream imbued
/// with the classic locale is available everywhere and reads the same digits
/// on every machine.
///
/// Reached whenever the MySQL family answers with `DECIMAL`, which it does
/// for `AVG` and for `SUM` over an integer column, so it is on the path of
/// every aggregate a query can ask for.
[[nodiscard]] double parse_double(std::string_view text) {
    std::istringstream stream{std::string(text)};
    stream.imbue(std::locale::classic());
    double value = 0.0;
    stream >> value;
    return stream.fail() ? 0.0 : value;
}

/// How a fetched column is held in its Slot.
enum class Storage { integer, real, text };

[[nodiscard]] Storage storage_for(enum_field_types type) noexcept {
    switch (type) {
        case MYSQL_TYPE_TINY:
        case MYSQL_TYPE_SHORT:
        case MYSQL_TYPE_LONG:
        case MYSQL_TYPE_INT24:
        case MYSQL_TYPE_LONGLONG:
        case MYSQL_TYPE_YEAR:
        case MYSQL_TYPE_BIT:
            return Storage::integer;
        case MYSQL_TYPE_FLOAT:
        case MYSQL_TYPE_DOUBLE:
            return Storage::real;
        default:
            // Strings, blobs, dates, times, decimals and JSON all come back
            // as text. DECIMAL in particular must not become a double.
            return Storage::text;
    }
}

[[nodiscard]] enum_field_types buffer_type_for(Storage s) noexcept {
    switch (s) {
        case Storage::integer: return MYSQL_TYPE_LONGLONG;
        case Storage::real:    return MYSQL_TYPE_DOUBLE;
        case Storage::text:    break;
    }
    return MYSQL_TYPE_STRING;
}

// ---------------------------------------------------------------------------
// Statement
// ---------------------------------------------------------------------------

class MySqlStatement final : public driver::Statement {
public:
    MySqlStatement(MYSQL_STMT* stmt, Dialect dialect, std::int64_t* affected,
                   bool* transaction_lost)
        : stmt_(stmt),
          dialect_(dialect),
          affected_(affected),
          transaction_lost_(transaction_lost) {
        const auto params = mysql_stmt_param_count(stmt_);
        param_slots_.resize(params);
        param_binds_.resize(params);
        clear_parameters();

        // Result metadata is absent for statements that return no rows, and
        // that is not an error -- INSERT and DDL land here.
        if (MYSQL_RES* meta = mysql_stmt_result_metadata(stmt_)) {
            const unsigned count  = mysql_num_fields(meta);
            MYSQL_FIELD*   fields = mysql_fetch_fields(meta);

            column_names_.reserve(count);
            storage_.reserve(count);
            unsigned_.reserve(count);
            for (unsigned i = 0; i < count; ++i) {
                column_names_.emplace_back(fields[i].name, fields[i].name_length);
                storage_.push_back(storage_for(fields[i].type));
                unsigned_.push_back((fields[i].flags & UNSIGNED_FLAG) != 0);
            }
            mysql_free_result(meta);

            result_slots_.resize(count);
            result_binds_.resize(count);
            std::memset(result_binds_.data(), 0, result_binds_.size() * sizeof(MYSQL_BIND));
        }
    }

    ~MySqlStatement() override { mysql_stmt_close(stmt_); }

    void note_if_transaction_lost(unsigned int code) noexcept {
        if (transaction_lost_ != nullptr && ends_the_transaction(code)) {
            *transaction_lost_ = true;
        }
    }

    // -- binding ---------------------------------------------------------

    void bind_null(int index) override {
        auto [slot, bind] = param(index);   // ParamRef holds references
        bind.buffer_type   = MYSQL_TYPE_NULL;
        slot.is_null       = 1;
        set_is_null(bind, slot);
    }

    void bind(int index, bool value) override {
        auto [slot, bind] = value_param(index);   // ParamRef holds references
        slot.integer     = value ? 1 : 0;
        // Not MYSQL_TYPE_TINY: that tells the client to read one byte out of
        // an eight-byte buffer, which is the low byte only on a
        // little-endian host. The server coerces a BIGINT into TINYINT(1)
        // without complaint, and this stays correct everywhere.
        bind.buffer_type = MYSQL_TYPE_LONGLONG;
        bind.buffer      = &slot.integer;
        bind.is_unsigned = 0;
    }

    void bind(int index, std::int64_t value) override {
        auto [slot, bind] = value_param(index);   // ParamRef holds references
        slot.integer       = value;
        bind.buffer_type = MYSQL_TYPE_LONGLONG;
        bind.buffer      = &slot.integer;
        bind.is_unsigned = 0;
    }

    void bind(int index, std::uint64_t value) override {
        auto [slot, bind] = value_param(index);   // ParamRef holds references
        // The same eight bytes as the signed binding; is_unsigned is what
        // tells the server the top bit is magnitude rather than sign, and it
        // is the whole difference between storing 2^63 and storing -2^63.
        slot.integer     = static_cast<std::int64_t>(value);
        bind.buffer_type = MYSQL_TYPE_LONGLONG;
        bind.buffer      = &slot.integer;
        bind.is_unsigned = 1;
    }

    void bind(int index, double value) override {
        auto [slot, bind] = value_param(index);   // ParamRef holds references
        slot.real        = value;
        bind.buffer_type = MYSQL_TYPE_DOUBLE;
        bind.buffer      = &slot.real;
    }

    void bind(int index, std::string_view value) override {
        auto [slot, bind] = value_param(index);   // ParamRef holds references
        slot.buffer.assign(value.begin(), value.end());
        slot.length      = static_cast<unsigned long>(slot.buffer.size());
        bind.buffer_type = MYSQL_TYPE_STRING;
        // An empty string still needs a non-null buffer pointer, or the
        // client treats the parameter as absent.
        bind.buffer        = slot.buffer.empty() ? const_cast<char*>("") : slot.buffer.data();
        bind.buffer_length = slot.length;
        bind.length        = &slot.length;
    }

    void bind(int index, std::span<const std::byte> value) override {
        auto [slot, bind] = value_param(index);   // ParamRef holds references
        slot.buffer.resize(value.size());
        std::memcpy(slot.buffer.data(), value.data(), value.size());
        slot.length        = static_cast<unsigned long>(value.size());
        bind.buffer_type   = MYSQL_TYPE_BLOB;
        bind.buffer        = slot.buffer.empty() ? const_cast<char*>("") : slot.buffer.data();
        bind.buffer_length = slot.length;
        bind.length        = &slot.length;
    }

    [[nodiscard]] int parameter_count() const override {
        return static_cast<int>(param_slots_.size());
    }

    // -- execution -------------------------------------------------------

    [[nodiscard]] bool step() override {
        if (!executed_) {
            execute_once();
        }
        if (result_slots_.empty()) {
            // No result set: one step runs the statement and reports done.
            return false;
        }
        return fetch_row();
    }

    void reset() override {
        if (executed_) {
            mysql_stmt_free_result(stmt_);
            mysql_stmt_reset(stmt_);
            executed_ = false;
        }
        clear_parameters();
    }

    // -- results ---------------------------------------------------------

    [[nodiscard]] int column_count() const override {
        return static_cast<int>(column_names_.size());
    }

    [[nodiscard]] std::string column_name(int index) const override {
        return at(column_names_, index);
    }

    [[nodiscard]] bool is_null(int index) const override {
        return result_slots_.at(static_cast<std::size_t>(index)).is_null != 0;
    }

    [[nodiscard]] bool get_bool(int index) const override { return get_int64(index) != 0; }

    [[nodiscard]] std::int64_t get_int64(int index) const override {
        const auto  i    = static_cast<std::size_t>(index);
        const auto& slot = result_slots_.at(i);
        // mysql_stmt_fetch does not touch the buffer for a NULL value, so
        // without this the previous row's number comes back. SQLite returns
        // zero, and the materialiser is written against that.
        if (slot.is_null != 0) {
            return 0;
        }
        switch (storage_.at(i)) {
            case Storage::integer: return slot.integer;
            case Storage::real:    return static_cast<std::int64_t>(slot.real);
            case Storage::text:    break;
        }
        std::int64_t value = 0;
        const char*  first = slot.buffer.data();
        std::from_chars(first, first + slot.buffer.size(), value);
        return value;
    }

    [[nodiscard]] double get_double(int index) const override {
        const auto  i    = static_cast<std::size_t>(index);
        const auto& slot = result_slots_.at(i);
        if (slot.is_null != 0) {
            return 0.0;
        }
        switch (storage_.at(i)) {
            case Storage::real:    return slot.real;
            case Storage::integer: return static_cast<double>(slot.integer);
            case Storage::text:    break;
        }
        return parse_double(std::string_view(slot.buffer.data(), slot.buffer.size()));
    }

    [[nodiscard]] std::string get_string(int index) const override {
        const auto  i    = static_cast<std::size_t>(index);
        const auto& slot = result_slots_.at(i);
        switch (storage_.at(i)) {
            case Storage::integer: return std::format("{}", slot.integer);
            case Storage::real:    return std::format("{}", slot.real);
            case Storage::text:    break;
        }
        return std::string(slot.buffer.data(), slot.buffer.size());
    }

    [[nodiscard]] std::vector<std::byte> get_blob(int index) const override {
        const auto& slot = result_slots_.at(static_cast<std::size_t>(index));
        const auto* data = reinterpret_cast<const std::byte*>(slot.buffer.data());
        return std::vector<std::byte>(data, data + slot.buffer.size());
    }

private:
    struct ParamRef {
        Slot&       slot;
        MYSQL_BIND& bind;
    };

    /// Reset every parameter to a well-formed NULL bind.
    ///
    /// A zeroed MYSQL_BIND is not a NULL bind: buffer_type 0 is
    /// MYSQL_TYPE_DECIMAL, with a null buffer behind it. Leaving parameters
    /// that way means an unbound one is sent as a malformed DECIMAL rather
    /// than as NULL, which is what SQLite does and what a caller expects.
    void clear_parameters() {
        std::memset(param_binds_.data(), 0, param_binds_.size() * sizeof(MYSQL_BIND));
        for (std::size_t i = 0; i < param_slots_.size(); ++i) {
            param_slots_[i]             = Slot{};
            param_slots_[i].is_null     = 1;
            param_binds_[i].buffer_type = MYSQL_TYPE_NULL;
            set_is_null(param_binds_[i], param_slots_[i]);
        }
    }

    /// Begin binding a value, clearing any NULL flag left by a previous bind.
    ///
    /// libmysql checks *is_null before it looks at the buffer, so a
    /// parameter rebound after bind_null() would otherwise still be sent as
    /// NULL and the new value dropped without a word. SQLite overwrites
    /// unconditionally; the two backends have to agree.
    [[nodiscard]] ParamRef value_param(int index) {
        ParamRef ref  = param(index);
        ref.slot.is_null = 0;
        set_is_null(ref.bind, ref.slot);
        return ref;
    }

    [[nodiscard]] ParamRef param(int index) {
        const auto i = static_cast<std::size_t>(index);
        if (i >= param_slots_.size()) {
            // A programmer error, not a database fault (D11). The
            // distinction is load-bearing: recorded_fingerprint() catches
            // database_error wholesale to mean "no meta table yet", so a
            // query_error here would be swallowed and every startup would
            // silently re-read the entire live schema.
            throw std::invalid_argument(
                std::format("schemata: parameter index {} out of range (statement takes {})",
                            index, param_slots_.size()));
        }
        return {param_slots_[i], param_binds_[i]};
    }

    /// MYSQL_BIND::is_null points at bool on MySQL and my_bool on MariaDB.
    /// Both are one byte, so the cast is safe and keeps this source free of
    /// a compile-time dependency on which package is in use.
    static void set_is_null(MYSQL_BIND& bind, Slot& slot) {
        bind.is_null = reinterpret_cast<decltype(bind.is_null)>(&slot.is_null);
    }

    static void set_error(MYSQL_BIND& bind, Slot& slot) {
        bind.error = reinterpret_cast<decltype(bind.error)>(&slot.error);
    }

    template <typename T>
    [[nodiscard]] static T at(const std::vector<T>& v, int index) {
        return v.at(static_cast<std::size_t>(index));
    }

    void execute_once() {
        if (!param_binds_.empty() && mysql_stmt_bind_param(stmt_, param_binds_.data()) != 0) {
            raise_stmt(stmt_, dialect_, "binding parameters");
        }
        if (mysql_stmt_execute(stmt_) != 0) {
            note_if_transaction_lost(mysql_stmt_errno(stmt_));
            raise_stmt(stmt_, dialect_, "executing statement");
        }
        executed_ = true;

        if (affected_ != nullptr) {
            const auto rows = mysql_stmt_affected_rows(stmt_);
            // The API reports failure as (unsigned)-1.
            *affected_ = rows == static_cast<my_ulonglong>(-1)
                             ? 0
                             : static_cast<std::int64_t>(rows);
        }

        if (result_slots_.empty()) {
            return;
        }

        // Variable-length columns are bound with a null buffer so the first
        // fetch reports their true length instead of silently truncating.
        // Fixed-width columns get their storage up front.
        for (std::size_t i = 0; i < result_slots_.size(); ++i) {
            auto& slot = result_slots_[i];
            auto& bind = result_binds_[i];

            bind.buffer_type = buffer_type_for(storage_[i]);
            bind.length      = &slot.length;
            set_is_null(bind, slot);
            set_error(bind, slot);

            switch (storage_[i]) {
                case Storage::integer:
                    bind.buffer        = &slot.integer;
                    bind.buffer_length = sizeof(slot.integer);
                    // Taken from the column's own flag rather than assumed.
                    // Fetching a BIGINT UNSIGNED into a buffer declared
                    // signed makes the client clamp anything above 2^63 to
                    // the signed maximum -- silently, and with the original
                    // value gone.
                    bind.is_unsigned = unsigned_[i] ? 1 : 0;
                    break;
                case Storage::real:
                    bind.buffer        = &slot.real;
                    bind.buffer_length = sizeof(slot.real);
                    break;
                case Storage::text:
                    bind.buffer        = nullptr;
                    bind.buffer_length = 0;
                    break;
            }
        }

        if (mysql_stmt_bind_result(stmt_, result_binds_.data()) != 0) {
            raise_stmt(stmt_, dialect_, "binding results");
        }

        // Buffer the whole result client-side. Without this the connection
        // stays busy until the result is drained, and any other statement on
        // it fails with "commands out of sync".
        if (mysql_stmt_store_result(stmt_) != 0) {
            raise_stmt(stmt_, dialect_, "storing result");
        }
    }

    [[nodiscard]] bool fetch_row() {
        const int rc = mysql_stmt_fetch(stmt_);

        if (rc == MYSQL_NO_DATA) {
            return false;
        }
        // Truncation is expected here rather than exceptional: every
        // variable-length column was deliberately bound with no buffer so
        // that this first fetch would report its real length.
        if (rc != 0 && rc != MYSQL_DATA_TRUNCATED) {
            raise_stmt(stmt_, dialect_, "fetching row");
        }

        for (std::size_t i = 0; i < result_slots_.size(); ++i) {
            if (storage_[i] != Storage::text) {
                continue;
            }
            auto& slot = result_slots_[i];
            auto& bind = result_binds_[i];

            if (slot.is_null != 0 || slot.length == 0) {
                slot.buffer.clear();
                continue;
            }

            slot.buffer.resize(slot.length);
            bind.buffer        = slot.buffer.data();
            bind.buffer_length = slot.length;

            if (mysql_stmt_fetch_column(stmt_, &bind, static_cast<unsigned>(i), 0) != 0) {
                raise_stmt(stmt_, dialect_, std::format("fetching column {}", i));
            }

            // Restore the no-buffer state so the next row re-reports its
            // own length rather than reusing this row's.
            bind.buffer        = nullptr;
            bind.buffer_length = 0;
        }

        return true;
    }

    MYSQL_STMT*   stmt_;
    Dialect       dialect_;
    std::int64_t* affected_;

    /// The connection's flag, so a statement that lost the transaction can
    /// say so where the commit will look. Owned by the connection, which
    /// outlives every statement prepared on it.
    bool*         transaction_lost_ = nullptr;
    bool          executed_ = false;

    std::vector<Slot>        param_slots_;
    std::vector<MYSQL_BIND>  param_binds_;

    /// Whether each result column is an unsigned type, from its field flags.
    std::vector<bool>        unsigned_;
    std::vector<Slot>        result_slots_;
    std::vector<MYSQL_BIND>  result_binds_;
    std::vector<Storage>     storage_;
    std::vector<std::string> column_names_;
};

// ---------------------------------------------------------------------------
// Connection
// ---------------------------------------------------------------------------

class MySqlConnection final : public driver::Connection {
public:
    explicit MySqlConnection(MYSQL* handle) noexcept
        : handle_(handle), dialect_(detect_dialect(handle)) {}

    ~MySqlConnection() override { mysql_close(handle_); }

    [[nodiscard]] Dialect dialect() const noexcept override { return dialect_; }

    [[nodiscard]] std::string server_version() const override {
        const char* info = mysql_get_server_info(handle_);
        return info ? info : "";
    }

    [[nodiscard]] std::unique_ptr<driver::Statement> prepare(std::string_view sql) override {
        MYSQL_STMT* stmt = mysql_stmt_init(handle_);
        if (stmt == nullptr) {
            raise_conn(handle_, dialect_, "allocating statement");
        }
        if (mysql_stmt_prepare(stmt, sql.data(), static_cast<unsigned long>(sql.size())) != 0) {
            // Capture the error before closing, which clears it.
            const auto code    = mysql_stmt_errno(stmt);
            const auto state   = std::string(mysql_stmt_sqlstate(stmt));
            const auto message = std::string(mysql_stmt_error(stmt));
            mysql_stmt_close(stmt);
            raise(dialect_, code, state, message, std::format("preparing '{}'", sql));
        }
        return std::make_unique<MySqlStatement>(stmt, dialect_, &affected_,
                                                &transaction_lost_);
    }

    void execute(std::string_view sql) override {
        if (mysql_real_query(handle_, sql.data(), static_cast<unsigned long>(sql.size())) != 0) {
            if (ends_the_transaction(mysql_errno(handle_))) {
                transaction_lost_ = true;
            }
            raise_conn(handle_, dialect_, std::format("executing '{}'", sql));
        }

        // Even a statement expected to return nothing must have its results
        // drained, or the connection stays busy and the *next* statement
        // fails with "commands out of sync" -- an error attributed to the
        // wrong statement entirely.
        //
        // A null result is ambiguous: it means either "this statement
        // returns no rows" or "the transfer failed". mysql_errno tells them
        // apart, and treating a failure as success would leave affected_
        // read from a connection in an undefined state.
        if (MYSQL_RES* result = mysql_store_result(handle_)) {
            mysql_free_result(result);
        } else if (mysql_errno(handle_) != 0) {
            raise_conn(handle_, dialect_, std::format("reading the result of '{}'", sql));
        }

        // Read the count before draining any further: mysql_next_result
        // moves on to the next statement's result and the count moves with
        // it, so asking afterwards reports the wrong statement's rows.
        const auto rows = mysql_affected_rows(handle_);
        affected_       = rows == static_cast<my_ulonglong>(-1)
                              ? 0
                              : static_cast<std::int64_t>(rows);

        while (mysql_more_results(handle_) != 0) {
            if (mysql_next_result(handle_) > 0) {
                raise_conn(handle_, dialect_,
                           std::format("reading the next result of '{}'", sql));
            }
            if (MYSQL_RES* result = mysql_store_result(handle_)) {
                mysql_free_result(result);
            } else if (mysql_errno(handle_) != 0) {
                raise_conn(handle_, dialect_, std::format("reading the result of '{}'", sql));
            }
        }
    }

    [[nodiscard]] std::int64_t affected_rows() const override { return affected_; }

    [[nodiscard]] std::int64_t last_insert_id() const override {
        return static_cast<std::int64_t>(mysql_insert_id(handle_));
    }

    // -- transactions ----------------------------------------------------

    void do_begin() override {
        transaction_lost_ = false;
        execute("START TRANSACTION");
    }
    void do_commit() override { execute("COMMIT"); }
    void do_rollback() override { execute("ROLLBACK"); }

    /// Only ever answers "gone", and only when the server said so.
    ///
    /// `std::nullopt` is the honest default: the state lives in the status
    /// flags of every packet, but libmysqlclient exposes `MYSQL::server_status`
    /// and MariaDB Connector/C does not, so one source file cannot read it on
    /// both -- and reaching into a vendor struct laid out the way one of them
    /// lays it out is how a library starts caring which client it was linked
    /// against. What can be known portably is known: a statement that came
    /// back with a deadlock or lock-wait timeout took the transaction with
    /// it, and that is recorded here.
    [[nodiscard]] std::optional<bool> server_in_transaction() const override {
        return transaction_lost_ ? std::optional<bool>{false} : std::nullopt;
    }

    // The rest of the story, for the reader who wonders why this is not a
    // straight read of the connection's state. The state is in the
    // status flags of every packet the server sends, but the two client
    // libraries do not agree on how to read it: libmysqlclient exposes
    // `MYSQL::server_status` and MariaDB Connector/C does not, so the same
    // source file cannot reach it on both. Reaching into a vendor struct
    // that happens to be laid out the way one of them lays it out is how a
    // library starts caring which client it was linked against.
    //
    // The case that matters is covered instead where it happens: a statement
    // the server rolls the transaction back for says so in its error code,
    // and `note_transaction_ended_by` below records it.

    void savepoint(std::string_view name) override {
        execute(std::format("SAVEPOINT {}", quote_identifier(name, dialect_)));
    }

    void release_savepoint(std::string_view name) override {
        execute(std::format("RELEASE SAVEPOINT {}", quote_identifier(name, dialect_)));
    }

    void rollback_to(std::string_view name) override {
        execute(std::format("ROLLBACK TO SAVEPOINT {}", quote_identifier(name, dialect_)));
    }

    [[nodiscard]] bool is_alive() override {
        // This is what makes pooling correct rather than merely convenient:
        // the server closes idle connections after wait_timeout, eight hours
        // by default, and a pool that hands out a dead one is worse than no
        // pool at all.
        return mysql_ping(handle_) == 0;
    }

private:
    MYSQL*       handle_;

    /// Set when a statement came back with an error that rolls the whole
    /// transaction back. Cleared by the next begin().
    bool         transaction_lost_ = false;
    Dialect      dialect_;
    std::int64_t affected_ = 0;
};

/// What to report on a failure that happens before the server has spoken.
///
/// The dialect normally follows the server version (D5), but at connect time
/// there is no version to read. The archive's own flavour is the closest
/// honest answer, and it is right whenever the connection was pointed at the
/// matching server.
constexpr Dialect connect_time_dialect =
#if defined(SCHEMATA_FLAVOUR_MARIADB)
    Dialect::mariadb;
#else
    Dialect::mysql;
#endif

[[nodiscard]] std::unique_ptr<driver::Connection> connect(MySqlOptions options) {
    MYSQL* handle = mysql_init(nullptr);
    if (handle == nullptr) {
        throw connection_error("schemata: mysql_init failed (out of memory)",
                               connect_time_dialect, 0);
    }

    // Set before connecting: the character set is negotiated as part of the
    // handshake, so applying it afterwards would leave the first statements
    // running under the server default.
    if (!options.charset.empty()) {
        mysql_options(handle, MYSQL_SET_CHARSET_NAME, options.charset.c_str());
    }

    const bool  use_socket = !options.socket.empty();
    const char* socket     = use_socket ? options.socket.c_str() : nullptr;
    const char* host       = use_socket ? nullptr : options.host.c_str();

    if (mysql_real_connect(handle,
                           host,
                           options.user.c_str(),
                           options.password.c_str(),
                           options.database.empty() ? nullptr : options.database.c_str(),
                           use_socket ? 0 : options.port,
                           socket,
                           0) == nullptr) {
        const auto code    = mysql_errno(handle);
        const auto state   = std::string(mysql_sqlstate(handle));
        const auto message = std::string(mysql_error(handle));
        mysql_close(handle);
        // Name whichever endpoint was actually used, or the message points
        // at a host and port that were never contacted.
        const auto endpoint = options.socket.empty()
                                  ? std::format("{}:{}", options.host, options.port)
                                  : std::format("socket '{}'", options.socket);
        raise(connect_time_dialect, code, state, message,
              std::format("connecting to {} as '{}'", endpoint, options.user));
    }

    return std::make_unique<MySqlConnection>(handle);
}

} // namespace

} // namespace schemata

// One MySQL-family archive per binary, enforced by the linker.
//
// Both flavours define this one symbol, so linking sch_mysql and sch_mariadb
// into the same executable is a duplicate-definition error that names the
// problem, rather than a build that succeeds and quietly binds every mysql_*
// call to whichever client library the linker happened to read first. CMake
// refuses the combination before it gets here (src/CMakeLists.txt); this is
// for a build that does not go through CMake.
//
// It lives in this file because this object is the one a program linking
// the archive always pulls in: it holds the factory.
extern "C" {
extern const char schemata_link_error_sch_mysql_and_sch_mariadb_cannot_share_a_binary;
const char schemata_link_error_sch_mysql_and_sch_mariadb_cannot_share_a_binary = 0;
}

namespace schemata {

#if defined(SCHEMATA_FLAVOUR_MARIADB)
std::unique_ptr<driver::Connection> mariadb(MariaDbOptions options) {
    return connect(std::move(options));
}
#else
std::unique_ptr<driver::Connection> mysql(MySqlOptions options) {
    return connect(std::move(options));
}
#endif

} // namespace schemata
