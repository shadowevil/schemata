# A consumer that links both MySQL-family archives. Configuring it must fail.
#
# Run by the parent project's `mysql_and_mariadb_are_refused_in_one_target`
# test, which passes only when the failure names the property the installed
# targets carry for this. Never build it by hand: a build that got past the
# configure would bind every mysql_* call to whichever client library the
# linker read first.

cmake_minimum_required(VERSION 3.21)
project(schemata_both_clients LANGUAGES CXX)

# No CMAKE_CXX_STANDARD here either, for the reason the parent gives: the
# standard has to arrive through the link interface. This project is not
# expected to reach a compile, but it should fail on the guard rather than on
# a header that would not parse anyway.

find_package(Schemata CONFIG REQUIRED COMPONENTS mysql mariadb)

add_executable(both_clients ../main.cpp)
target_link_libraries(both_clients PRIVATE Schemata::core Schemata::mysql Schemata::mariadb)
target_compile_definitions(both_clients PRIVATE CONSUMER_HAS_MYSQL CONSUMER_HAS_MARIADB)
