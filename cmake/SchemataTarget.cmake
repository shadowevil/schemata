# Shared target configuration: warnings, conformance flags, IDE grouping.

function(schemata_configure_target target)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4                  # high warning level
            /permissive-         # standard conformance
            /Zc:__cplusplus      # report the real __cplusplus value
            /Zc:preprocessor     # conformant preprocessor
            /Zc:inline           # discard unreferenced internal functions
            /utf-8               # source and execution charset
            /MP                  # parallel compilation
            /EHsc)               # standard C++ exception model
        if(SCHEMATA_WERROR)
            target_compile_options(${target} PRIVATE /WX)
        endif()
        # Deterministic, debuggable Release builds.
        target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:/Zi>)
        # Linker options only apply to things that are actually linked; a
        # static archive is assembled by the librarian, not the linker.
        get_target_property(_type ${target} TYPE)
        if(_type STREQUAL "EXECUTABLE" OR _type STREQUAL "SHARED_LIBRARY")
            target_link_options(${target} PRIVATE
                $<$<CONFIG:Release>:/DEBUG>
                $<$<CONFIG:Release>:/OPT:REF>
                $<$<CONFIG:Release>:/OPT:ICF>)
        endif()
    else()
        target_compile_options(${target} PRIVATE
            -Wall -Wextra -Wpedantic
            -Wnon-virtual-dtor
            -Wcast-align
            -Wunused
            -Woverloaded-virtual
            -Wdouble-promotion)

        # Shadowing: locals only.
        #
        # GCC's plain -Wshadow also reports a scoped enumerator that shares a
        # name with something at namespace scope, so `ColumnType::timestamp`
        # is flagged for shadowing the `schemata::timestamp` alias. Nothing
        # can confuse the two -- an enum class enumerator is unreachable
        # unqualified -- and the alternative is renaming one of them to suit
        # one compiler. Clang and MSVC do not report it at all.
        #
        # -Wshadow=local keeps the case that finds real bugs, a local hiding
        # another local or a parameter, and drops the namespace-scope case
        # that only produces this false positive here.
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
            target_compile_options(${target} PRIVATE -Wshadow=local)
        else()
            target_compile_options(${target} PRIVATE -Wshadow)
        endif()

        if(SCHEMATA_WERROR)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()

    set_target_properties(${target} PROPERTIES
        FOLDER                   "Schemata"
        POSITION_INDEPENDENT_CODE ON)
endfunction()

# Mirror the on-disk layout into Solution Explorer / IDE folder views.
function(schemata_source_groups target)
    get_target_property(_sources ${target} SOURCES)
    if(_sources)
        source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${_sources})
    endif()
endfunction()
