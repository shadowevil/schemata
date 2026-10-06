# No std::format call in src/ outside src/core/format.* (SCH-0032).
#
#   cmake -DSOURCE=<repo>/src -P no_direct_std_format.cmake
#
# src/ formats through detail::format, whose one std::vformat is compiled in
# core/format.cpp. A std::format call compiles the whole formatting machinery
# into the object that makes it, and an archive keeps every object's copy:
# that was 10 MB of the Debug sch_cored.lib. The size bound sees them all
# come back but not one at a time, so this looks for the call itself.
#
# Code only: string and character literals, // comments and /* */ comments
# are taken out of each line before it is searched, so prose that names
# std::format( is no hit. Raw strings (R"(...)") are not handled; src/ has
# none.

if(NOT SOURCE OR NOT IS_DIRECTORY "${SOURCE}")
    message(FATAL_ERROR "no_direct_std_format.cmake: pass -DSOURCE=<src directory>")
endif()

file(GLOB_RECURSE _files "${SOURCE}/*.cpp" "${SOURCE}/*.h")
list(FILTER _files EXCLUDE REGEX "/core/format\\.(h|cpp)$")

set(_hits "")
set(_searched 0)
foreach(_file IN LISTS _files)
    math(EXPR _searched "${_searched} + 1")
    file(READ "${_file}" _text)
    if(NOT _text MATCHES "std::format\\(")
        continue()
    endif()
    # One list element per line: semicolons, brackets and a backslash ending
    # a line kept out of the way of CMake's list splitting first.
    string(REPLACE ";" "<semicolon>" _text "${_text}")
    string(REPLACE "\\\n" "<backslash>\n" _text "${_text}")
    string(REPLACE "[" "<open>" _text "${_text}")
    string(REPLACE "]" "<close>" _text "${_text}")
    string(REPLACE "\n" ";" _lines "${_text}")

    set(_number 0)
    set(_in_block OFF)
    foreach(_line IN LISTS _lines)
        math(EXPR _number "${_number} + 1")
        # Literals first, so a quote cannot open or close a comment.
        # One pass for both, so a quote inside the other kind ('"') is
        # read as part of its literal and cannot hide what follows.
        string(REGEX REPLACE "\"([^\"\\\\]|\\\\.)*\"|'([^'\\\\]|\\\\.)*'" "\"\"" _line
               "${_line}")
        set(_code "")
        while(NOT _line STREQUAL "")
            if(_in_block)
                string(FIND "${_line}" "*/" _end)
                if(_end EQUAL -1)
                    set(_line "")
                else()
                    math(EXPR _end "${_end} + 2")
                    string(SUBSTRING "${_line}" ${_end} -1 _line)
                    set(_in_block OFF)
                endif()
            else()
                string(FIND "${_line}" "/*" _open)
                string(FIND "${_line}" "//" _rest)
                if(NOT _rest EQUAL -1 AND (_open EQUAL -1 OR _rest LESS _open))
                    string(SUBSTRING "${_line}" 0 ${_rest} _part)
                    string(APPEND _code "${_part}")
                    set(_line "")
                elseif(NOT _open EQUAL -1)
                    string(SUBSTRING "${_line}" 0 ${_open} _part)
                    string(APPEND _code "${_part}")
                    math(EXPR _open "${_open} + 2")
                    string(SUBSTRING "${_line}" ${_open} -1 _line)
                    set(_in_block ON)
                else()
                    string(APPEND _code "${_line}")
                    set(_line "")
                endif()
            endif()
        endwhile()
        if(_code MATCHES "std::format\\(")
            file(RELATIVE_PATH _relative "${SOURCE}" "${_file}")
            list(APPEND _hits "src/${_relative}:${_number}")
        endif()
    endforeach()
endforeach()

if(_hits)
    list(LENGTH _hits _count)
    list(JOIN _hits "\n  " _shown)
    message(FATAL_ERROR
        "no_direct_std_format: ${_count} std::format call(s) in src/. Call detail::format "
        "from \"core/format.h\" instead; it checks the format string the same way and "
        "compiles the formatting once, in core/format.cpp:\n  ${_shown}")
endif()
message(STATUS "no_direct_std_format: ${_searched} files, no std::format call")
