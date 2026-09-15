# One executable, one CTest entry per suite.
#
# The suite name is passed as argv[1], so CTest reports sqlite, mysql and
# mariadb separately without needing a test name registry generated at
# configure time.

add_executable(sch_tests
    main.cpp
    test_ddl.cpp
    test_diff_order.cpp
    test_dml.cpp
    test_expr.cpp
    test_query.cpp
    test_rebuild.cpp
    test_scaffold.cpp
    test_validate.cpp
    test_identifier.cpp
    test_model.cpp
    test_pool.cpp
    test_value.cpp)

target_link_libraries(sch_tests PRIVATE sch_core)

# std::getenv is perfectly standard; only MSVC's CRT objects to it, and the
# "secure" alternative is compiler-specific. Silencing the warning keeps the
# test code portable, which matters more here than appeasing one CRT.
target_compile_definitions(sch_tests PRIVATE _CRT_SECURE_NO_WARNINGS)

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

# Engine suites are compiled in only when that engine was built, and skip at
# runtime when no server is configured. A machine with no database still
# gets a green suite.
if(TARGET sch_sqlite)
    target_sources(sch_tests PRIVATE test_sqlite.cpp)
    target_link_libraries(sch_tests PRIVATE sch_sqlite)
    add_test(NAME sqlite COMMAND sch_tests sqlite)
endif()

if(TARGET sch_mysql)
    target_sources(sch_tests PRIVATE test_mysql.cpp)
    target_link_libraries(sch_tests PRIVATE sch_mysql)
    add_test(NAME mysql COMMAND sch_tests mysql)
endif()

if(TARGET sch_mariadb)
    target_sources(sch_tests PRIVATE test_mariadb.cpp)
    target_link_libraries(sch_tests PRIVATE sch_mariadb)
    add_test(NAME mariadb COMMAND sch_tests mariadb)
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
