# The writer: an older Schemata, and the fixture from this tree.
#
# Built by tests/upgrade/upgrade.cmake once per baseline commit. The fixture is
# the only source the two builds share, so whatever the older library makes of
# it is exactly what the newer one is asked to take over.

cmake_minimum_required(VERSION 3.23)
project(SchemataUpgradeWriter LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# History is not gated on warnings a newer compiler has learned to give.
set(SCHEMATA_WERROR OFF CACHE BOOL "" FORCE)
set(SCHEMATA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(SCHEMATA_BUILD_SCAFFOLD OFF CACHE BOOL "" FORCE)
set(SCHEMATA_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

add_subdirectory("${SCHEMATA_BASELINE_SOURCE}" schemata)

function(upgrade_writer engine archive)
    add_executable(writer_${engine} writer.cpp)
    target_link_libraries(writer_${engine} PRIVATE ${archive})
    target_include_directories(writer_${engine} PRIVATE "${SCHEMATA_UPGRADE_FIXTURE}")
    string(TOUPPER "${engine}" upper)
    target_compile_definitions(writer_${engine} PRIVATE
        SCH_UPGRADE_WRITER_${upper} _CRT_SECURE_NO_WARNINGS)
    if(MSVC)
        target_compile_options(writer_${engine} PRIVATE /bigobj)
    endif()
    # One directory for every baseline's writers, named by commit, so the
    # driver finds each without knowing how its build was laid out.
    set_target_properties(writer_${engine} PROPERTIES
        OUTPUT_NAME              "writer_${engine}_${SCHEMATA_UPGRADE_BASELINE}"
        RUNTIME_OUTPUT_DIRECTORY "${SCHEMATA_UPGRADE_WRITER_DIR}/$<CONFIG>")
endfunction()

if(TARGET sch_sqlite)
    upgrade_writer(sqlite sch_sqlite)
endif()
if(TARGET sch_mysql)
    upgrade_writer(mysql sch_mysql)
endif()
if(TARGET sch_mariadb)
    upgrade_writer(mariadb sch_mariadb)
endif()
