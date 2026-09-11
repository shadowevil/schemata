# Schemata

Code-first relational mapping and schema management for C++20, targeting
SQLite, MySQL and MariaDB.

The C++ code is the authoritative schema. Schemata builds the database from
it, heals drift, attests that a live database matches, and can scaffold
entities back out of a database that already exists.

> **Status: early.** The driver layer is complete and tested against all
> three engines. The model, query DSL, differ and scaffolder are designed but
> not yet implemented. See [docs/plans](docs/plans) for what lands next.

## Why

Entity Framework Core's useful half, without the parts that do not survive
the trip to C++, and without Qt, a custom compiler pass, or a vendored
database client. See [docs/DESIGN.md](docs/DESIGN.md) for the decisions and
the survey of existing C++ ORMs.

## What it will look like

```cpp
#include <schemata/schemata.h>
#include <schemata/sqlite.h>

struct User {
    std::int64_t               id;
    std::string                email;
    std::optional<std::string> display_name;
    schemata::timestamp        created_at;
    std::vector<Post>          posts;   // filled only by include()
};

template <> struct schemata::Entity<User> {
    static void describe(schemata::EntityBuilder<User>& e) {
        e.table("users");
        e.key(&User::id).identity();
        e.prop(&User::email).max_length(255).required().unique();
        e.has_many(&User::posts).with_one(&Post::author)
         .foreign_key(&Post::author_id).on_delete(schemata::Cascade);
    }
};

schemata::Context db{schemata::sqlite("app.db")};
db.ensure_schema();

auto users = db.query<User>()
               .where(col(&User::email) == address && col(&User::active) == true)
               .order_by(desc(&User::created_at))
               .take(20)
               .to_vector();
```

Three front doors onto one schema differ:

```cpp
db.ensure_schema();               // build and heal
auto drift = db.verify_schema();  // attest only, change nothing
db.migrate();                     // apply ordered migrations, schema and data
```

Destructive operations are refused by default. `ensure_schema()` can only add
and widen unless destruction is explicitly opted into.

## Layout

Four archives. Backends are chosen at **link time**, not by preprocessor
switch: include the header for the engine you want and link the matching
archive.

| Archive | Contents | Header |
|---|---|---|
| `sch_core` | Model, query, differ, context. No vendor headers. | `<schemata/schemata.h>` |
| `sch_sqlite` | SQLite | `<schemata/sqlite.h>` |
| `sch_mysql` | Oracle MySQL client | `<schemata/mysql.h>` |
| `sch_mariadb` | MariaDB Connector/C | `<schemata/mariadb.h>` |

Including a backend header without linking its archive is a link error naming
the missing factory, rather than a silent misconfiguration.

## Vendor libraries

**Schemata ships no vendor files.** The implementer supplies SQLite, MySQL
Connector/C and MariaDB Connector/C. `vendor/` is gitignored and exists for
local development only.

Point the build at what you have:

```
-DSCHEMATA_SQLITE_AMALGAMATION=<dir containing sqlite3.c and sqlite3.h>
-DMySQLClient_ROOT=<MySQL install prefix>
-DMariaDBClient_ROOT=<MariaDB install prefix>
```

Any engine whose client is not found is skipped with a message rather than
failing the build.

## Building

Requires CMake 3.21+ and a compiler with C++20 `<format>` and `<chrono>`
calendar support: **MSVC 19.29** (VS 2019 16.11), **GCC 13**, or **Clang 17**.

```bash
cmake --preset vs          # Visual Studio solution
cmake --build out/build/vs --config Debug
ctest --test-dir out/build/vs -C Debug
```

Presets are also provided for Ninja on Windows, Linux and macOS. Copy
`CMakePresets.json` patterns into a local `CMakeUserPresets.json` to add your
own vendor paths; that file is gitignored.

Visual Studio users can Open Folder on the repository root and pick a preset
directly.

## Testing

```bash
ctest --test-dir out/build/vs -C Debug
```

Four suites: `core`, `sqlite`, `mysql`, `mariadb`. The first two need no
server. The engine suites read credentials from the environment and **skip**
rather than fail when unconfigured, so the suite stays green on a machine
with no database. See [tests/README.md](tests/README.md).

Every live test creates its own scratch database and drops only that
database in teardown. The suite is safe to point at a server holding real
data.

## Platform support

Windows, Linux and macOS are all first class. There are no platform
conditionals in the library: linking the vendor client directly, rather than
resolving its symbols at runtime, is what makes that possible.

## Licence

Not yet chosen. Worth deciding deliberately, since Oracle's
`libmysqlclient` is GPL (with a FOSS exception) and MariaDB Connector/C is
LGPL, which bears on how a consuming project can distribute a binary linking
them.
