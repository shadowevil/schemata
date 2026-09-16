# A consumer that vendors Schemata as a subdirectory.
#
# The other consumer project reads the installed export; this one is the
# shape HOW_TO_VENDOR.md leads with, and nothing tested it. The two fail
# differently: an install carries the export's INTERFACE properties, while
# add_subdirectory hands over live targets, and a property that only reaches
# a consumer one of those ways is a defect only one of these can see.
#
#   cmake -S tests/vendored -B <dir> -DSCHEMATA_REPO=<repo root> \
#         -DSCHEMATA_SQLITE_AMALGAMATION=<dir with sqlite3.c>
#   cmake --build <dir>
#   ctest --test-dir <dir>
#
# No CMAKE_CXX_STANDARD here, deliberately -- see tests/consumer for why.
# Schemata has to bring C++20 with it through the link interface, and this is
# where a compiler whose default is older proves that it does.

cmake_minimum_required(VERSION 3.23)
project(schemata_vendored LANGUAGES CXX)

set(SCHEMATA_REPO "" CACHE PATH "Schemata repository root to vendor")
if(NOT SCHEMATA_REPO)
    message(FATAL_ERROR "schemata_vendored: set -DSCHEMATA_REPO=<repo root>")
endif()

# What HOW_TO_VENDOR.md tells a SQLite-only consumer to write. The engines
# default to ON, so a consumer that wants one names the other two.
set(SCHEMATA_BUILD_MYSQL   OFF CACHE BOOL "" FORCE)
set(SCHEMATA_BUILD_MARIADB OFF CACHE BOOL "" FORCE)

add_subdirectory("${SCHEMATA_REPO}" schemata_build)

# Neither the tests nor the scaffold CLI should have been built: both default
# to "am I the top-level project", which as a subdirectory is no. A consumer
# that gets our test suite in its build has a defect to hear about.
foreach(_unwanted sch_tests sch_tests_mariadb schemata_scaffold)
    if(TARGET ${_unwanted})
        message(FATAL_ERROR
            "schemata_vendored: vendoring built ${_unwanted}. SCHEMATA_BUILD_TESTS and "
            "SCHEMATA_BUILD_SCAFFOLD default to the standalone flag and must stay off "
            "for a consumer that did not ask.")
    endif()
endforeach()

if(NOT TARGET Schemata::sqlite)
    message(FATAL_ERROR
        "schemata_vendored: no Schemata::sqlite. Point SCHEMATA_SQLITE_AMALGAMATION at a "
        "directory holding sqlite3.c and sqlite3.h, or install a system SQLite.")
endif()

add_executable(vendored main.cpp)
target_link_libraries(vendored PRIVATE Schemata::sqlite)

enable_testing()
add_test(NAME vendored_runs COMMAND vendored)
