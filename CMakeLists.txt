cmake_minimum_required(VERSION 3.16)
project(stanzaparser C)
include(GNUInstallDirs)

set(CMAKE_C_STANDARD 11)

find_package(EXPAT 2.6.0 REQUIRED) # XML_SetReparseDeferralEnabled

if("${CMAKE_SOURCE_DIR}" STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}")
    set(SP_DEFAULT_BUILD_TESTS ON)
else()
    set(SP_DEFAULT_BUILD_TESTS OFF)
endif()
option(SP_BUILD_TESTS "Build the test suite" ${SP_DEFAULT_BUILD_TESTS})

set(SP_MAX_DEPTH 64 CACHE STRING "Maximum parser element nesting depth")
set(SP_MAX_TEXT_BYTES 1048576 CACHE STRING "Maximum parser text/name bytes")
math(EXPR SP_MAX_STANZA_DEFAULT "${SP_MAX_TEXT_BYTES} * 4")
set(SP_MAX_STANZA_BYTES ${SP_MAX_STANZA_DEFAULT} CACHE STRING "Maximum parser arena bytes per stanza")

add_library(stanzaparser STATIC src/stanza_parser.c)
target_include_directories(stanzaparser PUBLIC include)
target_link_libraries(stanzaparser PRIVATE EXPAT::EXPAT)
target_compile_definitions(stanzaparser PUBLIC
    SP_MAX_DEPTH=${SP_MAX_DEPTH}
    SP_MAX_TEXT_BYTES=${SP_MAX_TEXT_BYTES}
    SP_MAX_STANZA_BYTES=${SP_MAX_STANZA_BYTES})

if(SP_BUILD_TESTS)
    enable_testing()

    add_executable(test_stanza_parser tests/test_stanza_parser.c)
    target_link_libraries(test_stanza_parser PRIVATE stanzaparser EXPAT::EXPAT)
    add_test(NAME sp_unit COMMAND test_stanza_parser)
endif()

option(SP_BUILD_FUZZERS "Build Clang libFuzzer targets" OFF)
if(SP_BUILD_FUZZERS)
    if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang|AppleClang")
        message(FATAL_ERROR
            "SP_BUILD_FUZZERS=ON requires Clang (libFuzzer); "
            "C compiler is ${CMAKE_C_COMPILER_ID}")
    endif()
    add_executable(test_fuzz_parser tests/fuzz_parser.c)
    target_link_libraries(test_fuzz_parser PRIVATE stanzaparser)
    target_compile_options(test_fuzz_parser PRIVATE
        -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g)
    target_link_options(test_fuzz_parser PRIVATE
        -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g)
endif()

install(TARGETS stanzaparser ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES include/stanza_parser.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
