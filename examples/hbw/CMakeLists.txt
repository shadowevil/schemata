# A real schema, compiled.
#
# The target exists so that 114 scaffolded describe() bodies are checked by the
# compiler on every build. Running it validates each model against all three
# dialects; `hbw_check --apply <file>` builds the schema on a SQLite database
# and asserts nothing drifts afterwards.

add_executable(hbw_check main.cpp)

target_link_libraries(hbw_check PRIVATE Schemata::core Schemata::sqlite)

target_include_directories(hbw_check PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

# 114 entities in one translation unit is past the number of sections a COFF
# object can hold. Not a Schemata limit and not a warning sign -- each
# describe() is a template instantiation and they add up -- but it is the kind
# of thing a schema this size runs into, so it is written down here rather than
# left for the next person to rediscover.
if(MSVC)
    target_compile_options(hbw_check PRIVATE /bigobj)
endif()

set_target_properties(hbw_check PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
)

# Run as well as compiled, so CI checks what the target exists to check: every
# model valid on all three dialects, and all six applied to a fresh SQLite
# database with nothing drifting. In memory, so each run starts empty.
add_test(NAME hbw_validates COMMAND hbw_check)
add_test(NAME hbw_applies_without_drift COMMAND hbw_check --apply :memory:)
