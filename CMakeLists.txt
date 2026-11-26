cmake_minimum_required(VERSION 3.16)
project(stanzaparser C)

set(CMAKE_C_STANDARD 11)

find_package(EXPAT 2.6.0 REQUIRED) # XML_SetReparseDeferralEnabled

add_library(stanzaparser STATIC src/stanza_parser.c)
target_include_directories(stanzaparser PUBLIC include)
target_link_libraries(stanzaparser PUBLIC EXPAT::EXPAT)

enable_testing()

add_executable(test_stanza_parser tests/test_stanza_parser.c)
target_link_libraries(test_stanza_parser PRIVATE stanzaparser EXPAT::EXPAT)
add_test(NAME unit COMMAND test_stanza_parser)
