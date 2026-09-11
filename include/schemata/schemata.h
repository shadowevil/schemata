#pragma once

// Schemata -- code-first relational mapping and schema management for C++.
//
// This umbrella header pulls in everything that is backend-agnostic: the
// model, the query DSL, the schema differ and the context. It deliberately
// declares no connection factory, because choosing a backend is a link-time
// decision rather than a preprocessor one.
//
// To connect, include the header for the engine you want and link the
// matching archive:
//
//     <schemata/sqlite.h>   -> sch_sqlite
//     <schemata/mysql.h>    -> sch_mysql
//     <schemata/mariadb.h>  -> sch_mariadb
//
// All of them need sch_core.

#include <schemata/core/converter.h>
#include <schemata/core/error.h>
#include <schemata/core/identifier.h>
#include <schemata/core/types.h>
#include <schemata/core/value.h>
#include <schemata/core/version.h>
#include <schemata/driver/driver.h>
#include <schemata/model/entity.h>
#include <schemata/model/model.h>
#include <schemata/sql/dialect.h>

// Landing here as the design settles:
//   <schemata/query/query.h>      -- where / order_by / take / to_vector
//   <schemata/schema/differ.h>    -- ensure_schema, verify_schema, migrate
//   <schemata/context/context.h>  -- Context, ConnectionPool, transactions
