# SPDX-License-Identifier: GPL-3.0-or-later
# Finds the test and benchmark libraries of Keep. Core finds all other libraries.
# Core skips GoogleTest and Google Benchmark when its own tests are off, so Keep finds them here.
# With vcpkg they come from vcpkg.json. With DC_FETCH_DEPS=ON, FetchContent downloads them.
include(FetchContent)

# The benchmarks use the test helpers, which use GoogleTest assertions.
if((KEEP_BUILD_TESTS OR KEEP_BUILD_BENCHMARKS) AND NOT TARGET GTest::gtest_main)
  find_package(GTest 1.14 CONFIG QUIET)
  if(NOT GTest_FOUND)
    if(NOT DC_FETCH_DEPS)
      message(FATAL_ERROR "GoogleTest not found. Use a vcpkg preset, or set DC_FETCH_DEPS=ON.")
    endif()
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(googletest
      URL https://github.com/google/googletest/releases/download/v1.15.2/googletest-1.15.2.tar.gz
      URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926)
    FetchContent_MakeAvailable(googletest)
    if(NOT TARGET GTest::gtest_main)
      add_library(GTest::gtest_main ALIAS gtest_main)
      add_library(GTest::gtest ALIAS gtest)
    endif()
  endif()
endif()

if(KEEP_BUILD_BENCHMARKS AND NOT TARGET benchmark::benchmark_main)
  find_package(benchmark 1.8 CONFIG QUIET)
  if(NOT benchmark_FOUND)
    if(NOT DC_FETCH_DEPS)
      message(FATAL_ERROR "Google Benchmark not found. Use a vcpkg preset, or set DC_FETCH_DEPS=ON.")
    endif()
    set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    set(BENCHMARK_ENABLE_WERROR OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(benchmark
      GIT_REPOSITORY https://github.com/google/benchmark.git
      GIT_TAG 192ef10025eb2c4cdd392bc502f0c852196baa48 # v1.9.5
      GIT_SHALLOW FALSE)
    FetchContent_MakeAvailable(benchmark)
  endif()
endif()

# nlohmann_json for the API types. With vcpkg, core finds it in its own folder scope, where the
# imported target is not visible to Keep, so Keep finds it again. With FetchContent, the target of
# core is global and this step is skipped.
if(NOT TARGET nlohmann_json::nlohmann_json)
  find_package(nlohmann_json 3.11 CONFIG REQUIRED)
endif()

# OpenSSL gives SHA-256 for the token hashes of keep_server.
find_package(OpenSSL REQUIRED)

# Drogon is the HTTP and WebSocket framework of keepd and keepctl (MIT). With vcpkg it comes from
# vcpkg.json. Without vcpkg, install it with the system package manager (libdrogon-dev on Debian
# and Ubuntu) or set KEEP_BUILD_SERVER=OFF to build only the libraries.
if(KEEP_BUILD_SERVER)
  find_package(Drogon CONFIG QUIET)
  if(NOT Drogon_FOUND)
    message(FATAL_ERROR "Drogon not found. Use a vcpkg preset, install Drogon, or set KEEP_BUILD_SERVER=OFF.")
  endif()
endif()
