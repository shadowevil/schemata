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

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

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

add_executable(consumer main.cpp)

# The names the documentation tells an implementer to link. If the export
# offers anything else, this fails to configure.
target_link_libraries(consumer PRIVATE Schemata::core)

foreach(_engine sqlite mysql mariadb)
    if(TARGET Schemata::${_engine})
        string(TOUPPER "${_engine}" _upper)
        target_link_libraries(consumer PRIVATE Schemata::${_engine})
        target_compile_definitions(consumer PRIVATE "CONSUMER_HAS_${_upper}")
        message(STATUS "consumer: linking Schemata::${_engine}")
    endif()
endforeach()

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
