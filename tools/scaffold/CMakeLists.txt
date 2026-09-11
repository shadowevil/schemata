# schemata scaffold -- reverse-engineers C++ entities from a live database.
#
# Links every engine that was built, because the tool has to connect to
# whatever the user points it at. The library itself never does this: a
# consuming project links exactly the one engine it needs.

add_executable(schemata_scaffold main.cpp)

set_target_properties(schemata_scaffold PROPERTIES OUTPUT_NAME schemata)

target_link_libraries(schemata_scaffold PRIVATE sch_core)

foreach(_engine sch_sqlite sch_mysql sch_mariadb)
    if(TARGET ${_engine})
        target_link_libraries(schemata_scaffold PRIVATE ${_engine})
        string(TOUPPER "${_engine}" _engine_upper)
        target_compile_definitions(schemata_scaffold PRIVATE "SCAFFOLD_HAS_${_engine_upper}")
    endif()
endforeach()

schemata_configure_target(schemata_scaffold)
set_target_properties(schemata_scaffold PROPERTIES FOLDER "Schemata/tools")
