cmake_minimum_required(VERSION 3.25)
project(mercury VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MERCURY_BUILD_TESTS "Build tests" ON)
option(MERCURY_BUILD_BENCH "Build benchmarks" OFF)
option(MERCURY_BUILD_APPS "Build the exchange simulator and feed handler" ON)
option(MERCURY_NATIVE "Tune for the build machine's CPU" OFF)
set(MERCURY_SANITIZER "" CACHE STRING "address,undefined  or  thread")

if(MERCURY_SANITIZER)
    add_compile_options(-fsanitize=${MERCURY_SANITIZER} -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${MERCURY_SANITIZER})
endif()

if(MERCURY_NATIVE)
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag(-march=native MERCURY_HAS_MARCH_NATIVE)
    check_cxx_compiler_flag(-mcpu=native MERCURY_HAS_MCPU_NATIVE)
    if(MERCURY_HAS_MARCH_NATIVE)
        add_compile_options(-march=native)
    elseif(MERCURY_HAS_MCPU_NATIVE)
        add_compile_options(-mcpu=native)
    endif()
endif()

find_package(Threads REQUIRED)

add_library(mercury_warnings INTERFACE)
target_compile_options(mercury_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)

add_library(mercury_core INTERFACE)
add_library(mercury::core ALIAS mercury_core)
target_include_directories(mercury_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(mercury_core INTERFACE cxx_std_20)

add_subdirectory(src)

if(MERCURY_BUILD_APPS)
    add_subdirectory(apps)
endif()

if(MERCURY_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(MERCURY_BUILD_BENCH)
    add_subdirectory(bench)
endif()
