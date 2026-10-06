# A program that links a vendored copy of the Debug sch_cored.lib, the way
# Helbreath does: the archive named by path from a directory of its own, no
# find_package, no Schemata build tree. Configured and built by relocate.cmake.
#
#   cmake -S . -B <dir> -DSCHEMATA_LIB_DIR=<dir holding sch_cored.lib>
#         -DSCHEMATA_INCLUDE_DIR=<installed include dir>

cmake_minimum_required(VERSION 3.23)
project(schemata_pdb_consumer LANGUAGES CXX)

set(SCHEMATA_LIB_DIR     "" CACHE PATH "Directory holding the vendored sch_cored.lib")
set(SCHEMATA_INCLUDE_DIR "" CACHE PATH "Schemata's public headers")
if(NOT SCHEMATA_LIB_DIR OR NOT SCHEMATA_INCLUDE_DIR)
    message(FATAL_ERROR "pdb_consumer: set SCHEMATA_LIB_DIR and SCHEMATA_INCLUDE_DIR")
endif()

add_executable(pdb_consumer main.cpp)
target_compile_features(pdb_consumer PRIVATE cxx_std_20)
target_include_directories(pdb_consumer PRIVATE "${SCHEMATA_INCLUDE_DIR}")
target_link_libraries(pdb_consumer PRIVATE "${SCHEMATA_LIB_DIR}/sch_cored.lib" dbghelp)

# /DEBUG so the link merges the archive's debug information into this
# program's PDB, which is where it has to find the archive's PDB.
# /INCREMENTAL:NO so a function's address is the function, not a thunk.
target_compile_options(pdb_consumer PRIVATE /Zi /utf-8)
target_link_options(pdb_consumer PRIVATE /DEBUG /INCREMENTAL:NO)
