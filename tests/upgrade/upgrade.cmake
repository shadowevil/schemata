# Upgrade tests: a database built by an older Schemata, taken over by this one.
#
# Every other test builds its database with the code under test, so none of
# them can see what an older release leaves behind -- a history table keyed
# the old way, a trigger in the old text, an index under the old name, a
# fingerprint from the old hash. Here each baseline commit is exported from
# git and built with a small writer that lays down the fixture: schema, rows
# and migration history. This build's sch_tests_upgrade then opens the result
# and checks that it is taken over without drift, without a rebuild and
# without running anything twice.
#
# Included from tests/CMakeLists.txt when SCHEMATA_BUILD_UPGRADE_TESTS is on.

include(ExternalProject)
find_package(Git REQUIRED)

# Full hashes, oldest first. Before the first release candidate there were no
# tags, so the early baselines are where each hardening round began and ended;
# after it, each is a release a user could have deployed. Every schema a user
# of this library could have built sits on one of them.
#
#   2179ded  before round 1
#   77824e2  end of round 1
#   e0705d2  end of round 2 (the schema code round 3 started from)
#   fbbbb1a  v0.1.0-rc.3, the release the first pilot aligned its databases with
#   656d641  v0.1.0-rc.6, the last before a key could name another schema, which
#            changed how every MySQL key is read
#   2f62d20  v0.1.0-rc.7, the release the pilot moved onto a MySQL server with
#   8f169a9  v0.1.0-rc.8, the last before migrations had a phase
#   b06fa7d  v0.1.0-rc.9, the last before the history table had notes
#   1da362e  v0.1.0-rc.10, the last before a model's default collation was diffed
#   fed066f  v0.1.0-rc.11, the last before a column followed the model's default
#   18797b3  v0.1.0-rc.12, the last before a model could retire a table
#   dd56111  v0.1.0-rc.13, the last before a fingerprint was hashed per engine
#   dd9de4c  v0.1.0-rc.14, the last before an index under a covered key's name was dropped
#   c008a82  v0.1.0-rc.15, the last before a varying row count was sent as fixed sizes
#   eb0a1b8  v0.1.0-rc.16, the last before a CHECK redefined under its name was replaced
#   1fea276  v0.1.0-rc.17, the last before a column was added where the model declares it
#   48f4e40  v0.1.0-rc.18, the last before a new key into a table the run creates waited for its seed
#   9abe426  v0.1.0-rc.19, the last before a model could declare a column rename
#   a57b643  v0.1.0-rc.20, the last before a migration could run after new columns
#   e2f8e9c  v0.1.0-rc.21, the last before migrate_and_ensure() had a before_seed hook
#   453e58e  v0.1.0-rc.22, the last before a delete could take a limit or a query a join
#   3e898d7  v0.1.0-rc.23, the last before the rows API could join by table name
#   ea70255  v0.1.0-rc.24, the last before a key could name a table another model owns
#   5d11dd7  v0.1.0-rc.25, the last before a numeric default on a new decimal or double column was probed
#   12e656c  v0.1.0-rc.26, the last before a changed migration could be accepted by id
#   030da39  v0.1.0-rc.27, the last before the row API could aggregate
#
# A cache variable, so a build directory configured before a baseline was
# added keeps its old list until it is given the new one.
set(SCHEMATA_UPGRADE_BASELINES
    "2179deda761f336f64f962c56f9a0d465a4e4d1b"
    "77824e2d850f86009410ec882425b0bb015961f0"
    "e0705d21c1fbffe60f71e8c7a31c32daef0c28d0"
    "fbbbb1a9ed2aa5c9970ae7a25ae0c0e1e24ffabb"
    "656d6411b163b6502866452c27cc86c264a0de39"
    "2f62d209d6a86baccf4452fa306e1c6550ba918b"
    "8f169a9c2b04ffa738430bf1c340d118a1c960a7"
    "b06fa7dbfe6e1ab3c362c434d5cdcc3a14a01ce4"
    "1da362e9d1d90e8822693d94b4e19ead7bc9dc9d"
    "fed066f9c192359f2f2182804af9648bf8909ece"
    "18797b3e0c56f770d70d7d7bdf5f012bb6c89a0c"
    "dd561117ba825677695625b112614e0c51e47c97"
    "dd9de4c6bc801808f7585995d52105dbafe29400"
    "c008a8269c18d43e28a5bd7225330fb0c6e20fb4"
    "eb0a1b8aa2f9495a093cf700823fdcd984c0279f"
    "1fea276ddc271207f62256a06cbfb3c27772fe22"
    "48f4e40c0e76356eb56372d0c51de25ecd721c22"
    "9abe4264d799dccd6cb5c3cd1ba338518bc01b7f"
    "a57b643036eec0c8f96a808ea7306977cf9ff7b4"
    "e2f8e9cf718f2fa503f4404d51eb16b5a15341de"
    "453e58e688610b7afc8019342010b65b45cbe9b4"
    "3e898d7cb466fd830db876e7433b9d447d90e23d"
    "ea70255a28e2700928531eeb2bcfd4caab05e488"
    "5d11dd7b1c57534c6997f7cf1e97f232784b9002"
    "12e656cca6512e7d8ae5ae1d0546fb850d60dc81"
    "030da39497be5d3a2056f16ac15fcc6b088dad6f"
    CACHE STRING "Commits whose databases this build must take over")

set(_upgrade_root "${CMAKE_BINARY_DIR}/upgrade")
set(_upgrade_writers "${_upgrade_root}/writers")
file(MAKE_DIRECTORY "${_upgrade_root}")

# The writer configures its baseline with this build's client libraries and
# SQLite, and builds only the engines this build has.
set(_upgrade_engine_args "")
foreach(_engine sqlite mysql mariadb)
    string(TOUPPER "${_engine}" _upper)
    if(TARGET sch_${_engine})
        list(APPEND _upgrade_engine_args "-DSCHEMATA_BUILD_${_upper}=ON")
    else()
        list(APPEND _upgrade_engine_args "-DSCHEMATA_BUILD_${_upper}=OFF")
    endif()
endforeach()
foreach(_var MySQLClient_INCLUDE_DIR MySQLClient_LIBRARY
             MariaDBClient_INCLUDE_DIR MariaDBClient_LIBRARY)
    if(${_var})
        list(APPEND _upgrade_engine_args "-D${_var}=${${_var}}")
    endif()
endforeach()
if(NOT CMAKE_CONFIGURATION_TYPES)
    list(APPEND _upgrade_engine_args "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}")
endif()

set(_upgrade_writer_targets "")
set(_upgrade_short_hashes "")

foreach(_sha IN LISTS SCHEMATA_UPGRADE_BASELINES)
    string(SUBSTRING "${_sha}" 0 7 _short)
    list(APPEND _upgrade_short_hashes "${_short}")
    set(_source "${_upgrade_root}/src-${_short}")

    # Exported once. A tree is never rebuilt from a different commit under
    # the same name, because the name is the commit.
    if(NOT EXISTS "${_source}/CMakeLists.txt")
        set(_tar "${_upgrade_root}/${_short}.tar")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" archive --format=tar
                    --output "${_tar}" "${_sha}"
            RESULT_VARIABLE _result
            ERROR_VARIABLE  _error)
        if(NOT _result EQUAL 0)
            message(FATAL_ERROR
                "SCHEMATA_BUILD_UPGRADE_TESTS: cannot export baseline ${_sha}: ${_error}\n"
                "A shallow clone does not hold it; 'git fetch --unshallow' does.")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${_tar}" DESTINATION "${_source}")
        file(REMOVE "${_tar}")
    endif()

    ExternalProject_Add(sch_upgrade_writer_${_short}
        SOURCE_DIR      "${CMAKE_CURRENT_SOURCE_DIR}/upgrade/writer"
        BINARY_DIR      "${_upgrade_root}/build-${_short}"
        CMAKE_ARGS
            "-DSCHEMATA_BASELINE_SOURCE=${_source}"
            "-DSCHEMATA_UPGRADE_BASELINE=${_short}"
            "-DSCHEMATA_UPGRADE_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/upgrade"
            "-DSCHEMATA_UPGRADE_WRITER_DIR=${_upgrade_writers}"
            "-DSCHEMATA_SQLITE_AMALGAMATION=${SCHEMATA_SQLITE_AMALGAMATION}"
            ${_upgrade_engine_args}
        BUILD_COMMAND   "${CMAKE_COMMAND}" --build <BINARY_DIR> --config $<CONFIG>
        INSTALL_COMMAND ""
        # The fixture belongs to this tree, so an edit to it has to reach the
        # writers; the rebuild itself is incremental.
        BUILD_ALWAYS    ON)
    set_target_properties(sch_upgrade_writer_${_short} PROPERTIES FOLDER "Schemata/tests/upgrade")
    list(APPEND _upgrade_writer_targets sch_upgrade_writer_${_short})
endforeach()

string(JOIN "," _upgrade_baseline_list ${_upgrade_short_hashes})

function(_sch_upgrade_driver target)
    # tests/ for the harness and the server configuration, upgrade/ for the
    # fixture the writers share.
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/upgrade")
    target_compile_definitions(${target} PRIVATE
        _CRT_SECURE_NO_WARNINGS
        "SCH_UPGRADE_BASELINES=\"${_upgrade_baseline_list}\"")
    add_dependencies(${target} ${_upgrade_writer_targets})
    schemata_configure_target(${target})
    set_target_properties(${target} PROPERTIES FOLDER "Schemata/tests/upgrade")
endfunction()

function(_sch_upgrade_test suite target)
    add_test(NAME ${suite} COMMAND ${target} ${suite})
    set_tests_properties(${suite} PROPERTIES
        ENVIRONMENT "SCHEMATA_UPGRADE_WRITER_DIR=${_upgrade_writers}/$<CONFIG>")
endfunction()

# SQLite and MySQL share a driver, and MariaDB has its own, for the reason
# sch_tests and sch_tests_mariadb are split.
if(TARGET sch_sqlite OR TARGET sch_mysql)
    add_executable(sch_tests_upgrade main.cpp)
    _sch_upgrade_driver(sch_tests_upgrade)
    if(TARGET sch_sqlite)
        target_sources(sch_tests_upgrade PRIVATE upgrade/test_upgrade_sqlite.cpp)
        target_link_libraries(sch_tests_upgrade PRIVATE sch_sqlite)
        _sch_upgrade_test(upgrade_sqlite sch_tests_upgrade)
    endif()
    if(TARGET sch_mysql)
        target_sources(sch_tests_upgrade PRIVATE upgrade/test_upgrade_mysql.cpp)
        target_link_libraries(sch_tests_upgrade PRIVATE sch_mysql)
        _sch_upgrade_test(upgrade_mysql sch_tests_upgrade)
    endif()
endif()

if(TARGET sch_mariadb)
    add_executable(sch_tests_upgrade_mariadb main.cpp upgrade/test_upgrade_mariadb.cpp)
    _sch_upgrade_driver(sch_tests_upgrade_mariadb)
    target_link_libraries(sch_tests_upgrade_mariadb PRIVATE sch_mariadb)
    _sch_upgrade_test(upgrade_mariadb sch_tests_upgrade_mariadb)
endif()
