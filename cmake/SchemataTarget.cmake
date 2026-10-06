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
        # Debuggable Debug and Release builds, with the debug information in a
        # PDB rather than in the objects (/Zi, never /Z7). Embedded, it is
        # copied into every object of an archive -- a quarter more archive,
        # measured on sch_cored.lib -- where a PDB holds each type once.
        set_target_properties(${target} PROPERTIES MSVC_DEBUG_INFORMATION_FORMAT
            "$<$<CONFIG:Debug,Release,RelWithDebInfo>:ProgramDatabase>")
        if(NOT POLICY CMP0141)
            # CMake before 3.25 ignores the property. Debug has /Zi in its
            # default flags there; Release needs it said.
            target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:/Zi>)
        endif()
        get_target_property(_type ${target} TYPE)
        if(_type STREQUAL "STATIC_LIBRARY")
            schemata_archive_pdb(${target})
        endif()
        # Linker options only apply to things that are actually linked; a
        # static archive is assembled by the librarian, not the linker.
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

# An archive's compiler PDB: named after the archive and written beside it,
# sch_cored.lib's as sch_cored.pdb, so the two travel and install together.
#
# A static archive holds no debug information of its own. With /Zi its
# objects name the PDB the compiler wrote, and the linker of whatever links
# the archive reads it -- from the path the objects recorded, or failing that
# from beside the archive. Without it the link warns LNK4099 and the program
# cannot be stepped into Schemata. Left unnamed, the PDB took a generator's
# default name and place, and nothing installed it.
function(schemata_archive_pdb target)
    if(NOT MSVC)
        return()
    endif()
    get_target_property(_name ${target} OUTPUT_NAME)
    if(NOT _name)
        set(_name ${target})
    endif()
    get_target_property(_postfix ${target} DEBUG_POSTFIX)
    if(NOT _postfix)
        set(_postfix "")
    endif()
    # Where the archive goes. A multi-config generator appends the
    # configuration to both alike.
    get_target_property(_dir ${target} ARCHIVE_OUTPUT_DIRECTORY)
    if(NOT _dir)
        set(_dir "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    set_target_properties(${target} PROPERTIES
        COMPILE_PDB_NAME             "${_name}"
        COMPILE_PDB_NAME_DEBUG       "${_name}${_postfix}"
        COMPILE_PDB_OUTPUT_DIRECTORY "${_dir}")
endfunction()

# Install an archive's PDB beside the archive. OPTIONAL, because a
# configuration built without debug information (MinSizeRel) has none.
function(schemata_install_pdb target)
    if(NOT MSVC)
        return()
    endif()
    install(FILES "$<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_BASE_NAME:${target}>.pdb"
            DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            OPTIONAL)
endfunction()

# Mirror the on-disk layout into Solution Explorer / IDE folder views.
function(schemata_source_groups target)
    get_target_property(_sources ${target} SOURCES)
    if(_sources)
        source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}" FILES ${_sources})
    endif()
endfunction()
