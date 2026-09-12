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
