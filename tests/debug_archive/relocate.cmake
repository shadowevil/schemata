# A vendored copy of the Debug archive can still be debugged into (SCH-0032).
#
#   cmake -DSOURCE=<repo root> -DWORK=<scratch dir> -DGENERATOR=<generator>
#         [-DPLATFORM=<-A>] [-DTOOLSET=<-T>] [-DINSTANCE=<VS instance>]
#         [-DMAKE_PROGRAM=<make program>] [-DCXX=<compiler>] [-DC=<compiler>]
#         -P relocate.cmake
#
# The generator's settings are the calling build's, so the builds here use
# the same Visual Studio, or the same ninja. CXX and C only for a
# single-configuration generator (Ninja), which also gets
# CMAKE_BUILD_TYPE=Debug; a Visual Studio generator needs neither.
#
# What WORK holds is deleted when the test passes: the build is over 300 MB. A
# failure leaves it to look at.
#
# What Helbreath does with the archives: copy sch_cored.lib out of a build
# into its own tree and link it from there, on machines that never had the
# build. The steps:
#
# 1. Build sch_core alone, Debug, in WORK/build, and install it to
#    WORK/install. A build of its own, because the objects in an archive name
#    their PDB by the absolute path it was written to and the linker looks
#    there first: linked from the main build's archive, its PDB would be
#    found where the build left it, and a copy would prove nothing.
# 2. The install must hold sch_cored.pdb beside sch_cored.lib. Copy the
#    archive alone to WORK/bare, and the archive with its PDB to WORK/vendored;
#    then delete the PDB the build wrote, as the machine a copy goes to has
#    no such file.
# 3. Link consumer/ against WORK/bare with /DEBUG. That link has to warn
#    LNK4099 -- PDB not found -- or the PDB is being found somewhere other
#    than beside the copy, and step 4 would not show the copy works.
# 4. Link it against WORK/vendored. No LNK4099 this time; and the program,
#    run, resolves a Schemata function by name in its own PDB, with its
#    source file, line and parameters.

foreach(_var SOURCE WORK GENERATOR)
    if(NOT ${_var})
        message(FATAL_ERROR "relocate.cmake: pass -D${_var}=")
    endif()
endforeach()

# No MSBuild node outlives the test.
set(ENV{MSBUILDDISABLENODEREUSE} 1)

set(_generator -G "${GENERATOR}")
if(PLATFORM)
    list(APPEND _generator -A "${PLATFORM}")
endif()
if(TOOLSET)
    list(APPEND _generator -T "${TOOLSET}")
endif()
if(INSTANCE)
    list(APPEND _generator "-DCMAKE_GENERATOR_INSTANCE=${INSTANCE}")
endif()
if(MAKE_PROGRAM)
    list(APPEND _generator "-DCMAKE_MAKE_PROGRAM=${MAKE_PROGRAM}")
endif()
# A single-configuration generator is told the configuration and compiler;
# a Visual Studio one finds its own.
set(_toolchain "")
if(CXX)
    list(APPEND _toolchain -DCMAKE_BUILD_TYPE=Debug "-DCMAKE_CXX_COMPILER=${CXX}")
endif()
if(C)
    list(APPEND _toolchain "-DCMAKE_C_COMPILER=${C}")
endif()

function(run what)
    execute_process(COMMAND ${ARGN}
        RESULT_VARIABLE _result
        OUTPUT_VARIABLE _out
        ERROR_VARIABLE  _out)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "relocate.cmake: ${what} failed (${_result}):\n${_out}")
    endif()
    set(_output "${_out}" PARENT_SCOPE)
endfunction()

# 1. sch_core alone, built clean: the step-2 delete must not leave the next
#    run's build without the PDB it would otherwise not rewrite.
run("configuring Schemata"
    "${CMAKE_COMMAND}" -S "${SOURCE}" -B "${WORK}/build" ${_generator} ${_toolchain}
    -DSCHEMATA_BUILD_SQLITE=OFF -DSCHEMATA_BUILD_MYSQL=OFF -DSCHEMATA_BUILD_MARIADB=OFF
    -DSCHEMATA_BUILD_TESTS=OFF -DSCHEMATA_BUILD_SCAFFOLD=OFF -DSCHEMATA_BUILD_EXAMPLES=OFF)
run("building sch_core"
    "${CMAKE_COMMAND}" --build "${WORK}/build" --config Debug --target sch_core --clean-first)
file(REMOVE_RECURSE "${WORK}/install")
run("installing"
    "${CMAKE_COMMAND}" --install "${WORK}/build" --config Debug --prefix "${WORK}/install")

# 2. What the install holds, and the two copies.
set(_lib "${WORK}/install/lib/sch_cored.lib")
set(_pdb "${WORK}/install/lib/sch_cored.pdb")
foreach(_file "${_lib}" "${_pdb}")
    if(NOT EXISTS "${_file}")
        message(FATAL_ERROR "relocate.cmake: the install has no ${_file}")
    endif()
endforeach()
file(SIZE "${_lib}" _lib_size)
file(SIZE "${_pdb}" _pdb_size)
message(STATUS "installed: sch_cored.lib ${_lib_size} bytes, sch_cored.pdb ${_pdb_size} bytes")

file(REMOVE_RECURSE "${WORK}/bare" "${WORK}/vendored")
file(COPY "${_lib}" DESTINATION "${WORK}/bare")
file(COPY "${_lib}" "${_pdb}" DESTINATION "${WORK}/vendored")

file(GLOB_RECURSE _written "${WORK}/build/*sch_cored.pdb")
if(NOT _written)
    message(FATAL_ERROR "relocate.cmake: the build wrote no sch_cored.pdb to remove")
endif()
file(REMOVE ${_written})

# 3 and 4. The same program against each copy.
function(link_consumer name libdir)
    file(REMOVE_RECURSE "${WORK}/consumer_${name}")
    run("configuring the consumer against ${name}"
        "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_LIST_DIR}/consumer"
        -B "${WORK}/consumer_${name}"
        ${_generator} ${_toolchain}
        "-DSCHEMATA_LIB_DIR=${libdir}" "-DSCHEMATA_INCLUDE_DIR=${WORK}/install/include")
    run("building the consumer against ${name}"
        "${CMAKE_COMMAND}" --build "${WORK}/consumer_${name}" --config Debug)
    set(_output "${_output}" PARENT_SCOPE)
endfunction()

link_consumer(bare "${WORK}/bare")
if(NOT _output MATCHES "LNK4099")
    message(FATAL_ERROR
        "relocate.cmake: linking the archive without its PDB did not warn LNK4099, so the "
        "linker found sch_cored.pdb somewhere other than beside the copy and this test "
        "cannot show that the copy is enough. The link said:\n${_output}")
endif()
message(STATUS "without its PDB: LNK4099, as it should")

link_consumer(vendored "${WORK}/vendored")
if(_output MATCHES "LNK4099")
    message(FATAL_ERROR
        "relocate.cmake: the archive with its PDB beside it still warned LNK4099:\n${_output}")
endif()
message(STATUS "with its PDB beside it: no LNK4099")

file(GLOB_RECURSE _exe "${WORK}/consumer_vendored/*pdb_consumer.exe")
if(NOT _exe)
    message(FATAL_ERROR "relocate.cmake: no pdb_consumer.exe was built")
endif()
list(GET _exe 0 _exe)
execute_process(COMMAND "${_exe}"
    RESULT_VARIABLE _result OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
message(STATUS "pdb_consumer:\n${_out}")
if(NOT _result EQUAL 0)
    message(FATAL_ERROR "relocate.cmake: pdb_consumer could not resolve Schemata from its PDB")
endif()

# Passed: nothing here is wanted again, and the next run builds clean anyway.
# Only what this script made, by name.
foreach(_made build install bare vendored consumer_bare consumer_vendored)
    file(REMOVE_RECURSE "${WORK}/${_made}")
endforeach()
