#!/usr/bin/env bash
#
# Build and test with GCC, the way CI's `portable` leg does.
#
# The point is not that anyone develops on Linux. It is that MSVC accepts things
# the other two compilers reject, and a codebase written only against MSVC drifts
# into being a Windows codebase without anyone deciding that it should. GCC with
# -Werror is the guard. It has already caught a double promotion and a missing
# field initialiser that every Windows build was happy with.
#
# From Windows, where the compiler lives in WSL:
#
#     wsl -d Ubuntu -- bash /mnt/c/path/to/schemata/tools/gcc_check.sh
#
# Pass a build type as the first argument; it defaults to Debug. Run both, since
# Release turns on warnings Debug never reaches (the optimiser has to see the
# code before it can tell you the code is unreachable).
#
# MySQL and MariaDB are off because their client libraries are not installed
# here. SQLite comes from the vendored amalgamation, so nothing has to be.
set -euo pipefail

SRC=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
TYPE=${1:-Debug}
BUILD=${SCHEMATA_GCC_BUILD_DIR:-$HOME/schemata-gcc-$(echo "$TYPE" | tr '[:upper:]' '[:lower:]')}

# Not in the source tree: a build directory under /mnt/c is both slow and a
# second set of artefacts for the Windows build to trip over.
echo "== configure $TYPE -> $BUILD =="
cmake -S "$SRC" -B "$BUILD" -G "Unix Makefiles" \
  -DCMAKE_BUILD_TYPE="$TYPE" \
  -DSCHEMATA_WERROR=ON \
  -DSCHEMATA_SQLITE_AMALGAMATION="$SRC/vendor/sqlite" \
  -DSCHEMATA_BUILD_MYSQL=OFF \
  -DSCHEMATA_BUILD_MARIADB=OFF \
  -DSCHEMATA_BUILD_EXAMPLES=ON

echo "== build =="
cmake --build "$BUILD" -j "$(nproc)"

echo "== test =="
ctest --test-dir "$BUILD" --output-on-failure
