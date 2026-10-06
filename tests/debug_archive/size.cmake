# The Debug archive's size, against a bound (SCH-0032).
#
#   cmake -DARCHIVE=<sch_cored.lib> -DLIMIT=<bytes> [-DINLINE=OFF] -P size.cmake
#
# A consumer that vendors the archive keeps every copy of it in its history,
# and a host such as GitHub refuses a file past 100 MB. sch_cored.lib reached
# 99 MB in rc.16; it is 52.4 MB now, and 76.8 MB with /Z7. A wholesale return
# to calling std::format directly would make it 62.8 MB, which the bound
# catches with about 2.8 MB to spare; no_direct_std_format.cmake catches one
# call at a time.
#
# INLINE is SCHEMATA_DEBUG_INLINE. Off, the archive is /Ob0 by request and the
# bound was never meant for it: the check reports itself skipped.

if(DEFINED INLINE AND NOT INLINE)
    message(STATUS "debug_archive_size: skipped, SCHEMATA_DEBUG_INLINE is OFF (/Ob0)")
    return()
endif()

if(NOT ARCHIVE OR NOT LIMIT)
    message(FATAL_ERROR "size.cmake: pass -DARCHIVE=<archive> -DLIMIT=<bytes>")
endif()
if(NOT EXISTS "${ARCHIVE}")
    message(FATAL_ERROR "size.cmake: no archive at ${ARCHIVE}")
endif()

file(SIZE "${ARCHIVE}" _size)
get_filename_component(_name "${ARCHIVE}" NAME)
message(STATUS "${_name}: ${_size} bytes, bound ${LIMIT}")

# Its PDB, for the record; the bound is the archive's.
get_filename_component(_dir "${ARCHIVE}" DIRECTORY)
get_filename_component(_base "${ARCHIVE}" NAME_WE)
if(EXISTS "${_dir}/${_base}.pdb")
    file(SIZE "${_dir}/${_base}.pdb" _pdb)
    message(STATUS "${_base}.pdb: ${_pdb} bytes")
endif()

if(_size GREATER LIMIT)
    message(FATAL_ERROR
        "${_name} is ${_size} bytes, over the bound of ${LIMIT}. Look for what put it there "
        "before raising the bound: debug information embedded in the objects (/Z7, 76.8 MB) "
        "rather than in a PDB, /Ob0 on the archives (src/CMakeLists.txt, 99 MB), or "
        "std::format called in src/ rather than detail::format (src/core/format.h, 62.8 MB "
        "if every call went back).")
endif()
