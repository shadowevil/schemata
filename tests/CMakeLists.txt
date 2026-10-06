# One CTest entry per suite, from two executables.
#
# The suite name is passed as argv[1], so CTest reports sqlite, mysql and
# mariadb separately without needing a test name registry generated at
# configure time.
#
# sch_tests holds everything but the MariaDB suite, which gets an executable
# of its own. The two MySQL-family archives cannot share a binary -- their
# client libraries export the same mysql_* functions and the linker binds
# every call to whichever it reads first -- and when they did share this one,
# the MariaDB suite ran against Oracle's client for as long as it existed.

add_executable(sch_tests
    main.cpp
    test_bulk.cpp
    test_check_expr.cpp
    test_cross_schema.cpp
    test_server_check_rules.cpp
    test_split_script.cpp
    test_migration_files.cpp
    test_default_collation.cpp
    test_ddl.cpp
    test_diff_order.cpp
    test_dml.cpp
    test_expr.cpp
    test_query.cpp
    test_rebuild.cpp
    test_rows.cpp
    test_scaffold.cpp
    test_validate.cpp
    test_identifier.cpp
    test_model.cpp
    test_pool.cpp
    test_value.cpp
    test_harness.cpp)

target_link_libraries(sch_tests PRIVATE sch_core)

# test_check_expr.cpp reaches into src/ for the CHECK normaliser, which is
# internal and stays internal: it is the one piece of this library that has to
# read SQL rather than write it, and testing it through a database would test
# the database instead.
target_include_directories(sch_tests PRIVATE ${PROJECT_SOURCE_DIR}/src)

# std::getenv is perfectly standard; only MSVC's CRT objects to it, and the
# "secure" alternative is compiler-specific. Silencing the warning keeps the
# test code portable, which matters more here than appeasing one CRT.
target_compile_definitions(sch_tests PRIVATE _CRT_SECURE_NO_WARNINGS)

# Each engine's suite file instantiates every shared test header, and each
# entity those headers describe brings its own template instantiations. That
# passes COFF's default limit of 65,279 sections per object file, so MSVC
# needs the extended format. Other toolchains have no such limit.
if(MSVC)
    target_compile_options(sch_tests PRIVATE /bigobj)
endif()

schemata_configure_target(sch_tests)
set_target_properties(sch_tests PROPERTIES FOLDER "Schemata/tests")

# A scaffold, compiled.
#
# The scaffold suite checks the text the emitter writes, and text cannot show
# a member name that came out exactly as intended and is a macro wherever the
# header is included. sch_scaffold_probe emits a schema of macro-named columns
# while this builds, and compile_check.cpp compiles the result into the core
# suite beside <windows.h> -- so a macro missing from the escaper's list breaks
# this build rather than a consumer's.
add_executable(sch_scaffold_probe scaffold_compile/generate.cpp)
target_link_libraries(sch_scaffold_probe PRIVATE sch_core)
schemata_configure_target(sch_scaffold_probe)
set_target_properties(sch_scaffold_probe PROPERTIES FOLDER "Schemata/tests")

set(_scaffold_probe_dir "${CMAKE_CURRENT_BINARY_DIR}/scaffold_probe")
set(_scaffold_probe_headers
    "${_scaffold_probe_dir}/Macros.h"
    "${_scaffold_probe_dir}/MacroName.h"
    "${_scaffold_probe_dir}/CallingWord.h")
add_custom_command(
    OUTPUT ${_scaffold_probe_headers}
    COMMAND sch_scaffold_probe "${_scaffold_probe_dir}"
    DEPENDS sch_scaffold_probe
    COMMENT "Scaffolding a schema of macro-named columns"
    VERBATIM)

target_sources(sch_tests PRIVATE scaffold_compile/compile_check.cpp ${_scaffold_probe_headers})
set_source_files_properties(scaffold_compile/compile_check.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${_scaffold_probe_dir}")

# One entry per suite. A suite with no entry here is compiled, linked and
# never run -- which is how the expr suite sat unexecuted by CTest -- so the
# harness now fails a filter that matches nothing, and a new suite announces
# itself the first time this list is out of date.
add_test(NAME core COMMAND sch_tests core)
add_test(NAME expr COMMAND sch_tests expr)
add_test(NAME diff_order COMMAND sch_tests diff_order)

# The harness runs cases in a worker process and replaces one that crashes.
# This suite's first test aborts; the run is right only when that is reported
# and the test after it still passes. The exit code is a failure either way,
# so the output is what is checked.
add_test(NAME harness_crash COMMAND sch_tests harness_crash)
set_tests_properties(harness_crash PROPERTIES PASS_REGULAR_EXPRESSION
    "CRASH  harness_crash\\.a_test_that_crashes_is_reported.*pass  harness_crash\\.the_test_after_a_crash_still_runs.*1 passed, 1 failed, 0 skipped")

# Engine suites are compiled in only when that engine was built, and skip at
# runtime when no server is configured. A machine with no database still
# gets a green suite.
if(TARGET sch_sqlite)
    target_sources(sch_tests PRIVATE test_sqlite.cpp)
    target_link_libraries(sch_tests PRIVATE sch_sqlite)
    add_test(NAME sqlite COMMAND sch_tests sqlite)

    # Adoption, end to end.
    #
    # sch_scaffold_adopt builds the database another application would have
    # left behind, scaffolds a model from it while this builds, and
    # adopted_check.cpp then compiles those headers and uses them against the
    # same schema: validate, verify_schema, and a read of every stored value.
    # Generated at build time rather than checked in, so the test is about
    # what the scaffolder emits today.
    add_executable(sch_scaffold_adopt scaffold_compile/generate_adopted.cpp)
    target_link_libraries(sch_scaffold_adopt PRIVATE sch_core sch_sqlite)
    schemata_configure_target(sch_scaffold_adopt)
    set_target_properties(sch_scaffold_adopt PROPERTIES FOLDER "Schemata/tests")

    set(_adopted_dir "${CMAKE_CURRENT_BINARY_DIR}/scaffold_adopted")
    set(_adopted_headers "${_adopted_dir}/Adopted.h" "${_adopted_dir}/Customer.h")
    add_custom_command(
        OUTPUT ${_adopted_headers}
        COMMAND sch_scaffold_adopt "${_adopted_dir}"
        DEPENDS sch_scaffold_adopt "${CMAKE_CURRENT_SOURCE_DIR}/scaffold_compile/adopted_schema.h"
        COMMENT "Scaffolding a model from a database another application wrote"
        VERBATIM)

    target_sources(sch_tests PRIVATE scaffold_compile/adopted_check.cpp ${_adopted_headers})
    set_source_files_properties(scaffold_compile/adopted_check.cpp PROPERTIES
        INCLUDE_DIRECTORIES "${_adopted_dir}")

    # The CLI, as a program. How it reads its own arguments and how it opens a
    # database are properties of the executable rather than of the library, so
    # the only way to test them is to run it.
    if(TARGET schemata_scaffold)
        target_compile_definitions(sch_tests PRIVATE
            SCH_SCAFFOLD_CLI="$<TARGET_FILE:schemata_scaffold>")
        add_dependencies(sch_tests schemata_scaffold)
    endif()
endif()

# Each MySQL-family suite also compiles linked_client.cpp against its own
# client's headers, which asks the loaded library for its version and holds
# it to the header's. That is the check a shared binary failed.
if(TARGET sch_mysql)
    target_sources(sch_tests PRIVATE test_mysql.cpp linked_client.cpp)
    target_link_libraries(sch_tests PRIVATE sch_mysql)
    if(WIN32)
        target_link_libraries(sch_tests PRIVATE ws2_32)  # lost_reply_proxy.h
    endif()
    target_include_directories(sch_tests SYSTEM PRIVATE "${MySQLClient_INCLUDE_DIR}")
    add_test(NAME mysql COMMAND sch_tests mysql)
endif()

if(TARGET sch_mariadb)
    add_executable(sch_tests_mariadb main.cpp test_mariadb.cpp linked_client.cpp)
    target_link_libraries(sch_tests_mariadb PRIVATE sch_mariadb)
    target_include_directories(sch_tests_mariadb PRIVATE ${PROJECT_SOURCE_DIR}/src)
    if(WIN32)
        target_link_libraries(sch_tests_mariadb PRIVATE ws2_32)  # lost_reply_proxy.h
    endif()
    target_include_directories(sch_tests_mariadb SYSTEM PRIVATE "${MariaDBClient_INCLUDE_DIR}")
    target_compile_definitions(sch_tests_mariadb PRIVATE
        _CRT_SECURE_NO_WARNINGS SCH_TEST_CLIENT_MARIADB)
    if(MSVC)
        target_compile_options(sch_tests_mariadb PRIVATE /bigobj)  # as sch_tests, above
    endif()
    schemata_configure_target(sch_tests_mariadb)
    set_target_properties(sch_tests_mariadb PROPERTIES FOLDER "Schemata/tests")
    add_test(NAME mariadb COMMAND sch_tests_mariadb mariadb)
endif()

# And the linker refuses the pair when CMake is not there to. The probe links
# both archives by file rather than by target, which is what a hand-written
# build does and what the CMake guard cannot see; building it has to fail on
# the duplicate symbol mysql_driver.cpp defines for exactly this. Never part
# of ALL -- it is not meant to link -- so the test builds it itself.
if(TARGET sch_mysql AND TARGET sch_mariadb)
    add_executable(sch_link_guard_probe EXCLUDE_FROM_ALL link_guard/probe.cpp)
    target_link_libraries(sch_link_guard_probe PRIVATE
        sch_core
        "$<TARGET_FILE:sch_mysql>" "$<TARGET_FILE:sch_mariadb>"
        "${MySQLClient_LIBRARY}" "${MariaDBClient_LIBRARY}")
    add_dependencies(sch_link_guard_probe sch_mysql sch_mariadb)
    schemata_configure_target(sch_link_guard_probe)
    set_target_properties(sch_link_guard_probe PROPERTIES FOLDER "Schemata/tests")

    add_test(NAME link_guard
        COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}"
                --target sch_link_guard_probe --config $<CONFIG>)
    set_tests_properties(link_guard PROPERTIES
        PASS_REGULAR_EXPRESSION "schemata_link_error_sch_mysql_and_sch_mariadb_cannot_share_a_binary")
endif()

# The Debug archive, as a consumer that vendors it gets it (SCH-0032). MSVC
# only: GCC's archives are a fraction of the size and need no PDB, and these
# are questions about MSVC's debug information.
#
# debug_archive_size holds sch_cored.lib to a bound. It was 99 MB in rc.16:
# the bulk was every inline function each object calls, emitted into every
# object, and its debug information in the objects was under a third. /Ob1 on
# the Debug archives (src/CMakeLists.txt) took it to 63 MB, and compiling
# std::format once (src/core/format.h) to 52.4 MB. The bound is that and 15%
# to grow. It catches /Ob0 coming back (99 MB), and debug information embedded
# in the objects (/Z7: 76.8 MB at /Ob1). It catches a wholesale return to
# calling std::format directly (62.8 MB) with only about 2.8 MB to spare, so
# no_direct_std_format, below, watches for that call by name. GitHub refuses
# a file over 100 MB. With SCHEMATA_DEBUG_INLINE off the archive is /Ob0 by
# request, and the check reports itself skipped.
#
# debug_archive_relocated copies the installed archive and its PDB somewhere
# the build never was, and links and debugs a program against the copy: see
# debug_archive/relocate.cmake. It builds sch_core again on its own, so it
# runs alone, in Debug only like the size check.
#
# Debug only, two ways. A multi-config build registers both for Debug
# (CONFIGURATIONS), so `-C Release` leaves them out. A single-config build
# (Ninja) registers them only when it is a Debug build, and then with no
# CONFIGURATIONS, so a plain `ctest` runs them; a Release tree has no Debug
# archive to hold to the bound and does not register them at all.
set(_debug_archive_tests OFF)
set(_debug_only "")
if(MSVC)
    get_property(_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(_multi_config)
        set(_debug_archive_tests ON)
        set(_debug_only CONFIGURATIONS Debug)
    else()
        string(TOUPPER "${CMAKE_BUILD_TYPE}" _build_type)
        if(_build_type STREQUAL "DEBUG")
            set(_debug_archive_tests ON)
        endif()
    endif()
endif()

if(_debug_archive_tests)
    set(SCHEMATA_DEBUG_ARCHIVE_BOUND 60000000)
    add_test(NAME debug_archive_size ${_debug_only}
        COMMAND "${CMAKE_COMMAND}"
                "-DARCHIVE=$<TARGET_FILE:sch_core>"
                "-DLIMIT=${SCHEMATA_DEBUG_ARCHIVE_BOUND}"
                "-DINLINE=${SCHEMATA_DEBUG_INLINE}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/debug_archive/size.cmake")
    set_tests_properties(debug_archive_size PROPERTIES
        SKIP_REGULAR_EXPRESSION "debug_archive_size: skipped")

    set(_relocate_args
        "-DSOURCE=${PROJECT_SOURCE_DIR}"
        "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/debug_archive"
        "-DGENERATOR=${CMAKE_GENERATOR}")
    foreach(_pass PLATFORM:CMAKE_GENERATOR_PLATFORM TOOLSET:CMAKE_GENERATOR_TOOLSET
                  INSTANCE:CMAKE_GENERATOR_INSTANCE MAKE_PROGRAM:CMAKE_MAKE_PROGRAM)
        string(REPLACE ":" ";" _pass "${_pass}")
        list(GET _pass 0 _arg)
        list(GET _pass 1 _var)
        if(${_var})
            list(APPEND _relocate_args "-D${_arg}=${${_var}}")
        endif()
    endforeach()
    if(NOT _multi_config)
        list(APPEND _relocate_args
            "-DCXX=${CMAKE_CXX_COMPILER}" "-DC=${CMAKE_C_COMPILER}")
    endif()
    add_test(NAME debug_archive_relocated ${_debug_only}
        COMMAND "${CMAKE_COMMAND}" ${_relocate_args}
                -P "${CMAKE_CURRENT_SOURCE_DIR}/debug_archive/relocate.cmake")
    # It compiles sch_core in full; nothing else should be competing.
    set_tests_properties(debug_archive_relocated PROPERTIES RUN_SERIAL TRUE)
endif()

# Code in src/ formats through detail::format (src/core/format.h), which
# compiles std::format's machinery once; a direct std::format call compiles
# it again into its object. The size bound would see them all come back, but
# not a few, so this looks for the call by name, on every platform and in
# every configuration: debug_archive/no_direct_std_format.cmake.
add_test(NAME no_direct_std_format
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${PROJECT_SOURCE_DIR}/src"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/debug_archive/no_direct_std_format.cmake")

# Included rather than added as a subdirectory, so the upgrade tests get the
# skip code and the client libraries' loader path below like every other.
if(SCHEMATA_BUILD_UPGRADE_TESTS)
    include("${CMAKE_CURRENT_SOURCE_DIR}/upgrade/upgrade.cmake")
endif()

get_property(_all_tests DIRECTORY PROPERTY TESTS)

# 77 is the harness's "everything skipped" code; CTest renders that as
# skipped rather than as a hollow pass.
set_tests_properties(${_all_tests} PROPERTIES SKIP_RETURN_CODE 77)

# The client libraries are shared objects, so their directory has to be on
# the loader path at run time. Vendor binaries are never copied into the
# build tree; the search path is extended for the test process instead.
set(_vendor_runtime_dirs "")
foreach(_lib "${MySQLClient_LIBRARY}" "${MariaDBClient_LIBRARY}")
    if(_lib)
        get_filename_component(_dir "${_lib}" DIRECTORY)
        list(APPEND _vendor_runtime_dirs "${_dir}")
    endif()
endforeach()
list(REMOVE_DUPLICATES _vendor_runtime_dirs)

if(_vendor_runtime_dirs)
    if(WIN32)
        set(_path_var PATH)
    elseif(APPLE)
        set(_path_var DYLD_LIBRARY_PATH)
    else()
        set(_path_var LD_LIBRARY_PATH)
    endif()

    set(_path_mods "")
    foreach(_dir IN LISTS _vendor_runtime_dirs)
        list(APPEND _path_mods "${_path_var}=path_list_prepend:${_dir}")
    endforeach()

    set_tests_properties(${_all_tests} PROPERTIES ENVIRONMENT_MODIFICATION "${_path_mods}")
endif()
