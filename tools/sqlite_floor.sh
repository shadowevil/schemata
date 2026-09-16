#!/usr/bin/env bash
#
# Build and test against the oldest SQLite versions this library claims, the
# way CI's `sqlite-versions` leg does.
#
# The vendored amalgamation is current, so an ordinary build says nothing
# about the floor. What changes below it is not syntax but capability: no
# DROP COLUMN before 3.35, so dropping a column is planned as a table rebuild
# and is destructive there. A build that only ever sees a new SQLite cannot
# tell whether that path still works.
#
# From Windows, where the compiler lives in WSL:
#
#     wsl -d Ubuntu -- bash /mnt/c/path/to/schemata/tools/sqlite_floor.sh
#
# Needs network access the first time, to fetch each amalgamation; after that
# they are cached beside the build directories.
set -euo pipefail

SRC=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
WORK=${SCHEMATA_SQLITE_FLOOR_DIR:-$HOME/schemata-sqlite-floor}
mkdir -p "$WORK"

# The same three CI pins: the declared floor, the release that introduced
# DROP COLUMN, and one after it.
for spec in "3.34.1 3340100 2021" "3.35.5 3350500 2021" "3.37.2 3370200 2022"; do
  set -- $spec
  version=$1
  number=$2
  year=$3
  amalgamation="$WORK/amalgamation-$number"

  if [ ! -d "$amalgamation" ]; then
    curl -sfL -o "$WORK/$number.zip" "https://sqlite.org/$year/sqlite-amalgamation-$number.zip"
    # unzip is not on a stock Ubuntu image and python is.
    python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" \
      "$WORK/$number.zip" "$WORK"
    mv "$WORK/sqlite-amalgamation-$number" "$amalgamation"
  fi

  build="$WORK/build-$number"
  echo "== sqlite $version =="
  cmake -S "$SRC" -B "$build" -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Debug \
    -DSCHEMATA_WERROR=ON \
    -DSCHEMATA_SQLITE_AMALGAMATION="$amalgamation" \
    -DSCHEMATA_BUILD_MYSQL=OFF \
    -DSCHEMATA_BUILD_MARIADB=OFF \
    -DSCHEMATA_BUILD_EXAMPLES=ON >/dev/null
  cmake --build "$build" -j "$(nproc)" >/dev/null
  ctest --test-dir "$build" --output-on-failure | tail -4
done
