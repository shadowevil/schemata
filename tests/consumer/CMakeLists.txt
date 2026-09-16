# A consumer of the installed package, built the way an implementer builds.
#
# Deliberately a separate project rather than part of the build above it.
# Everything in that build reaches Schemata through targets it defines
# itself, so nothing there ever reads the installed export, resolves its
# dependencies, or looks for the scaffold binary. Three defects lived in
# that blind spot at once -- a target name only the alias made right, a link
# interface naming client libraries the package never taught anyone to find,
# and a CLI that was built and then not installed.
#
# Run it against an install tree:
#
#   cmake --install <build> --prefix <prefix>
#   cmake -S tests/consumer -B <dir> -DCMAKE_PREFIX_PATH=<prefix>
#   cmake --build <dir>
#   ctest --test-dir <dir>
#
# Add -DSCHEMATA_CONSUMER_COMPONENTS=sqlite to build the partial case, which
# is the one that was broken for as long as it existed.

cmake_minimum_required(VERSION 3.21)
project(schemata_consumer LANGUAGES CXX)

# No CMAKE_CXX_STANDARD here, deliberately.
#
# Setting it was hiding the thing this project exists to check. Schemata's own
# CMAKE_CXX_STANDARD governs Schemata's targets and nobody else's, so until
# sch_core declared cxx_std_20 as a PUBLIC compile feature, a consumer got its
# compiler's default and the public headers failed to parse. This project said
# nothing about it because it set the standard for itself.
#
# The standard has to arrive through the link interface. If this ever needs a
# CMAKE_CXX_STANDARD line again, that is the bug, not the fix.

# Which components to ask for. Empty is the plain form -- everything the
# package was built with -- and is what an implementer linking every engine
# writes. Naming some is the case that used to be impossible: the config
# resolved every client library before it read anything, so a consumer
# wanting only SQLite could not configure without installing two database
# clients it would never link, and no COMPONENTS name worked at all.
set(SCHEMATA_CONSUMER_COMPONENTS "" CACHE STRING
    "Components to pass to find_package(Schemata); empty asks for all of them")

if(SCHEMATA_CONSUMER_COMPONENTS)
    message(STATUS "consumer: asking for components [${SCHEMATA_CONSUMER_COMPONENTS}]")
    find_package(Schemata CONFIG REQUIRED COMPONENTS ${SCHEMATA_CONSUMER_COMPONENTS})
else()
    find_package(Schemata CONFIG REQUIRED)
endif()

# The names the documentation tells an implementer to link. If the export
# offers anything else, this fails to configure.
#
# Two executables, because Schemata::mysql and Schemata::mariadb cannot share
# one: their client libraries export the same functions, and the package
# refuses a target that links both. `consumer` takes SQLite and MySQL,
# `consumer_mariadb` takes MariaDB.
function(consumer_executable name)
    add_executable(${name} main.cpp)
    target_link_libraries(${name} PRIVATE Schemata::core)
    foreach(_engine IN LISTS ARGN)
        if(TARGET Schemata::${_engine})
            string(TOUPPER "${_engine}" _upper)
            target_link_libraries(${name} PRIVATE Schemata::${_engine})
            target_compile_definitions(${name} PRIVATE "CONSUMER_HAS_${_upper}")
            message(STATUS "consumer: ${name} links Schemata::${_engine}")
        endif()
    endforeach()
endfunction()

consumer_executable(consumer sqlite mysql)
if(TARGET Schemata::mariadb)
    consumer_executable(consumer_mariadb mariadb)
endif()

# An engine nobody asked for must not arrive anyway. This is the whole point
# of the split: its targets file is never read, so its link interface never
# names a client library the consumer has no reason to have.
if(SCHEMATA_CONSUMER_COMPONENTS)
    foreach(_engine sqlite mysql mariadb)
        if(NOT _engine IN_LIST SCHEMATA_CONSUMER_COMPONENTS AND TARGET Schemata::${_engine})
            message(FATAL_ERROR
                "consumer: asked for [${SCHEMATA_CONSUMER_COMPONENTS}] and got "
                "Schemata::${_engine} as well. The per-engine export is being read "
                "whether or not it was requested.")
        endif()
    endforeach()
endif()

enable_testing()
add_test(NAME consumer_runs COMMAND consumer)
if(TARGET consumer_mariadb)
    add_test(NAME consumer_mariadb_runs COMMAND consumer_mariadb)
endif()

# And a consumer that links both MySQL-family archives is refused while it
# configures, rather than built into a binary whose MariaDB calls land in
# Oracle's client. The refusal is a property the installed targets carry, so
# this is the only place it can be seen to survive the export: the build
# above uses its own targets and never reads it.
#
# It configures a project of its own, since the point is that configuring
# fails. The client libraries this configure already found are handed on, so
# the only thing that can stop it is the guard.
if(TARGET Schemata::mysql AND TARGET Schemata::mariadb)
    set(_both_args
        -S "${CMAKE_CURRENT_SOURCE_DIR}/both_clients"
        -B "${CMAKE_CURRENT_BINARY_DIR}/both_clients"
        -G "${CMAKE_GENERATOR}"
        "-DSchemata_DIR=${Schemata_DIR}")
    if(CMAKE_GENERATOR_PLATFORM)
        list(APPEND _both_args -A "${CMAKE_GENERATOR_PLATFORM}")
    endif()
    foreach(_var MySQLClient_LIBRARY MySQLClient_INCLUDE_DIR
                 MariaDBClient_LIBRARY MariaDBClient_INCLUDE_DIR)
        if(${_var})
            list(APPEND _both_args "-D${_var}=${${_var}}")
        endif()
    endforeach()

    add_test(NAME mysql_and_mariadb_are_refused_in_one_target
        COMMAND "${CMAKE_COMMAND}" ${_both_args})
    set_tests_properties(mysql_and_mariadb_are_refused_in_one_target PROPERTIES
        PASS_REGULAR_EXPRESSION "SCHEMATA_MYSQL_FAMILY_CLIENT")
endif()

# The scaffold CLI is part of the product, not a build artefact of it: the
# whole point of scaffolding is to run it against a database you already
# have, which an implementer can only do if it ships.
find_program(SCHEMATA_SCAFFOLD
    NAMES schemata
    HINTS "${Schemata_DIR}/../../../bin"
    PATH_SUFFIXES bin
    NO_DEFAULT_PATH
    DOC "The schemata scaffold CLI from the installed package")

if(SCHEMATA_SCAFFOLD)
    message(STATUS "consumer: found the scaffold CLI at ${SCHEMATA_SCAFFOLD}")
    add_test(NAME scaffold_is_installed COMMAND "${SCHEMATA_SCAFFOLD}" --version)

    # And it starts on a machine with no database client at all. The CLI links
    # every engine it was built with, and on Windows it used to import the
    # MySQL client at load time -- so without libmysql.dll on PATH it died
    # with 0xC0000135 and no message, even for --version or a SQLite file.
    # The test above could not see that: it ran wherever the client happened
    # to be on PATH already.
    #
    # Windows only, because that is where the dependency is resolved by PATH
    # and where the tool delay-loads it. System32 alone still holds the C++
    # runtime a Debug build needs.
    if(WIN32)
        set(_system_root "$ENV{SystemRoot}")
        if(NOT _system_root)
            set(_system_root "C:/Windows")
        endif()
        file(TO_NATIVE_PATH "${_system_root}/System32" _system32)
        add_test(NAME scaffold_starts_without_a_database_client
            COMMAND "${SCHEMATA_SCAFFOLD}" --version)
        set_tests_properties(scaffold_starts_without_a_database_client PROPERTIES
            ENVIRONMENT "PATH=${_system32}")
    endif()
else()
    message(FATAL_ERROR
        "consumer: the installed package has no scaffold CLI. It is built only when "
        "SCHEMATA_BUILD_SCAFFOLD is ON, and installed only alongside the archives.")
endif()
