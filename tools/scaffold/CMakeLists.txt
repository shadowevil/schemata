# schemata scaffold -- reverse-engineers C++ entities from a live database.
#
# Links SQLite and one archive of the MySQL family, because the tool has to
# connect to whatever the user points it at. The library itself never does
# this: a consuming project links exactly the engines it needs.

add_executable(schemata_scaffold main.cpp)

set_target_properties(schemata_scaffold PROPERTIES OUTPUT_NAME schemata)

target_link_libraries(schemata_scaffold PRIVATE sch_core)

# std::getenv is the portable way to read the password out of the
# environment, and MSVC deprecates it in favour of a Windows-only
# alternative. Reading it is not the unsafe part; putting a password on the
# command line would be, which is why the tool does not offer that.
target_compile_definitions(schemata_scaffold PRIVATE _CRT_SECURE_NO_WARNINGS)

# One MySQL-family archive, never both: the two clients export the same
# mysql_* functions, so a binary linking both binds every call to whichever
# library the linker read first, and CMake refuses the combination outright
# (src/CMakeLists.txt). The tool used to link both, and every mariadb://
# scaffold it ever ran went through Oracle's client. Either archive reaches
# either server, so both schemes are served by the one linked -- Oracle's
# client where it was built, MariaDB Connector/C otherwise.
set(_scaffold_engines "")
set(_scaffold_client_library "")
if(TARGET sch_sqlite)
    list(APPEND _scaffold_engines sch_sqlite)
endif()
if(TARGET sch_mysql)
    list(APPEND _scaffold_engines sch_mysql)
    set(_scaffold_client_library "${MySQLClient_LIBRARY}")
elseif(TARGET sch_mariadb)
    list(APPEND _scaffold_engines sch_mariadb)
    set(_scaffold_client_library "${MariaDBClient_LIBRARY}")
endif()

foreach(_engine IN LISTS _scaffold_engines)
    target_link_libraries(schemata_scaffold PRIVATE ${_engine})
    string(TOUPPER "${_engine}" _engine_upper)
    target_compile_definitions(schemata_scaffold PRIVATE "SCAFFOLD_HAS_${_engine_upper}")
endforeach()

# The database client is delay-loaded, so the tool starts without it.
#
# Linking a server engine used to mean importing its client DLL at load time,
# and neither the package nor the tool supplies it: on a machine without the
# client on PATH, `schemata --version` died with 0xC0000135 and printed
# nothing, and so did a scaffold of a SQLite file that needs no client at
# all. Delay-loaded, the DLL is looked for on the first call into it, and
# main.cpp checks for it before connecting so a missing one is reported by
# name.
#
# The DLL is named after the import library, which is how both clients ship.
# A static client leaves nothing to delay-load, and /DELAYLOAD on a DLL
# nothing is imported from only warns (LNK4199), so that warning is silenced
# rather than guessed around.
if(MSVC AND _scaffold_client_library)
    get_filename_component(_client_name "${_scaffold_client_library}" NAME_WE)
    target_link_options(schemata_scaffold PRIVATE "/DELAYLOAD:${_client_name}.dll" "/IGNORE:4199")
    target_link_libraries(schemata_scaffold PRIVATE delayimp)
endif()

schemata_configure_target(schemata_scaffold)
set_target_properties(schemata_scaffold PROPERTIES FOLDER "Schemata/tools")

# Installed with the rest of the package. Scaffolding from a live database is
# one of the reasons this library exists, and an implementer who installs
# rather than builds in-tree can only do it if the binary ships.
#
# Built only for a standalone build, which is the only kind anyone installs:
# a project consuming Schemata through add_subdirectory wants the archives,
# not a CLI that links engines it did not ask for.
if(SCHEMATA_STANDALONE)
    install(TARGETS schemata_scaffold RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
