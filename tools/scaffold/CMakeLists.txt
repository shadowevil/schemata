# schemata scaffold -- reverse-engineers C++ entities from a live database.
#
# Links every engine that was built, because the tool has to connect to
# whatever the user points it at. The library itself never does this: a
# consuming project links exactly the one engine it needs.

add_executable(schemata_scaffold main.cpp)

set_target_properties(schemata_scaffold PROPERTIES OUTPUT_NAME schemata)

target_link_libraries(schemata_scaffold PRIVATE sch_core)

# std::getenv is the portable way to read the password out of the
# environment, and MSVC deprecates it in favour of a Windows-only
# alternative. Reading it is not the unsafe part; putting a password on the
# command line would be, which is why the tool does not offer that.
target_compile_definitions(schemata_scaffold PRIVATE _CRT_SECURE_NO_WARNINGS)

foreach(_engine sch_sqlite sch_mysql sch_mariadb)
    if(TARGET ${_engine})
        target_link_libraries(schemata_scaffold PRIVATE ${_engine})
        string(TOUPPER "${_engine}" _engine_upper)
        target_compile_definitions(schemata_scaffold PRIVATE "SCAFFOLD_HAS_${_engine_upper}")
    endif()
endforeach()

# The database clients are delay-loaded, so the tool starts without them.
#
# Linking every engine used to mean importing libmysql.dll at load time, and
# neither the package nor the tool supplies it: on a machine without the MySQL
# client on PATH, `schemata --version` died with 0xC0000135 and printed
# nothing, and so did a scaffold of a SQLite file that needs no client at
# all. Delay-loaded, the DLL is looked for on the first call into it, and
# main.cpp checks for it before connecting so a missing one is reported by
# name.
#
# Both DLL names go on the list, because which of them is actually imported is
# the linker's decision: both import libraries export the same mysql_*
# functions, and each binds to whichever the linker reads first. /DELAYLOAD
# on a DLL nothing is imported from only warns (LNK4199), so that warning is
# silenced rather than guessed around.
if(MSVC AND (TARGET sch_mysql OR TARGET sch_mariadb))
    foreach(_client_library "${MySQLClient_LIBRARY}" "${MariaDBClient_LIBRARY}")
        if(_client_library)
            get_filename_component(_client_name "${_client_library}" NAME_WE)
            target_link_options(schemata_scaffold PRIVATE "/DELAYLOAD:${_client_name}.dll")
        endif()
    endforeach()
    target_link_options(schemata_scaffold PRIVATE "/IGNORE:4199")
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
# not a CLI that links every engine at once.
if(SCHEMATA_STANDALONE)
    install(TARGETS schemata_scaffold RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
