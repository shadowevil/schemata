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

cmake_minimum_required(VERSION 3.21)
project(schemata_consumer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Schemata CONFIG REQUIRED)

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
else()
    message(FATAL_ERROR
        "consumer: the installed package has no scaffold CLI. It is built only when "
        "SCHEMATA_BUILD_SCAFFOLD is ON, and installed only alongside the archives.")
endif()
