cmake_minimum_required(VERSION 3.20)
project(matching_engine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LOB_BUILD_TESTS "Build the unit tests" ON)
option(LOB_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(LOB_WERROR "Treat compiler warnings as errors" OFF)
option(LOB_BUILD_BENCHMARKS "Build the benchmark harness" ON)

if(LOB_SANITIZE)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    add_link_options(-fsanitize=address,undefined)
endif()

function(lob_set_warnings target)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    if(LOB_WERROR)
        target_compile_options(${target} PRIVATE -Werror)
    endif()
endfunction()

# ---- Library ----------------------------------------------------------------
add_library(lob src/order_book.cpp src/fast_order_book.cpp)
add_library(lob::lob ALIAS lob)
target_include_directories(lob PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
lob_set_warnings(lob)

# ---- Tests ------------------------------------------------------------------
if(LOB_BUILD_TESTS)
    enable_testing()

    # Use an installed GoogleTest if there is one (e.g. apt install libgtest-dev),
    # otherwise download it.
    find_package(GTest 1.14 QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        FetchContent_Declare(
            googletest
            URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        )
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()

    add_executable(lob_tests tests/order_book_test.cpp tests/differential_test.cpp tests/id_index_test.cpp)
    target_link_libraries(lob_tests PRIVATE lob::lob GTest::gtest_main)
    lob_set_warnings(lob_tests)

    include(GoogleTest)
    gtest_discover_tests(lob_tests)
endif()

# ---- Benchmarks -------------------------------------------------------------
if(LOB_BUILD_BENCHMARKS)
    add_executable(lob_bench bench/main.cpp bench/order_flow.cpp)
    target_link_libraries(lob_bench PRIVATE lob::lob)
    lob_set_warnings(lob_bench)
endif()
