#pragma once

// The database an application that never heard of Schemata would have left
// behind: plain SQLite DDL, declared types SQLite does not enforce, a column
// with no type at all, and rows already stored.
//
// Shared by two things, on purpose. `generate_adopted.cpp` builds it and
// scaffolds a model from it while the tests compile; `adopted_check.cpp`
// builds it again and reads it back through the headers that came out. One
// copy of the SQL means the schema that was scaffolded and the schema that is
// read are the same schema by construction rather than by agreement.

#include <schemata/driver/driver.h>

namespace sch_test::adopted {

/// The tables, as the other application's own migration wrote them.
inline void create(schemata::driver::Connection& db) {
    // Every declared type here is one SQLite stores under a different
    // affinity than its name suggests: DATETIME, DATE, TIMESTAMP and BOOLEAN
    // are all NUMERIC, and NUMERIC(10,2) is stored as whatever fits. Mapped by
    // affinity alone, each of these became a double.
    db.execute("CREATE TABLE customers ("
               "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
               "  name TEXT NOT NULL,"
               "  nickname,"  // no declared type at all: SQLite stores as written
               "  created_at DATETIME NOT NULL,"
               "  birthday DATE,"
               "  seen_at TIMESTAMP,"
               "  is_active BOOLEAN NOT NULL DEFAULT 1,"
               "  balance NUMERIC(10,2) NOT NULL DEFAULT 0,"
               "  rating REAL,"
               "  status TEXT NOT NULL DEFAULT 'new')");
    db.execute("CREATE INDEX ix_customers_name ON customers (name)");
}

/// And a row it had already stored, with a real value in every column.
inline void fill(schemata::driver::Connection& db) {
    db.execute("INSERT INTO customers (name, nickname, created_at, birthday, seen_at, "
               "                       is_active, balance, rating, status) "
               "VALUES ('Ada', 'countess', '2019-03-18 14:45:10', '1815-12-10', "
               "        '2021-07-04 08:00:00', 1, 1234.56, 4.5, 'active')");
}

} // namespace sch_test::adopted
