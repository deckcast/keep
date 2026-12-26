# SPDX-License-Identifier: GPL-3.0-or-later
# Top-level build file for DeckCast Keep, the asset server of the DeckCast suite.
cmake_minimum_required(VERSION 3.25)

project(deckcast-keep
  VERSION 0.1.0
  DESCRIPTION "DeckCast Keep: asset server and management client"
  LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The shared presets of core set the defaults of these options (cmake/presets/app-presets.json).
include(external/core/cmake/AppOptions.cmake)
dc_app_option(KEEP_BUILD_TESTS TESTS "Build the GoogleTest executables of Keep" ON)
dc_app_option(KEEP_BUILD_BENCHMARKS BENCHMARKS "Build the Google Benchmark executables of Keep" OFF)
option(KEEP_BUILD_SERVER "Build keepd and keepctl (needs Drogon)" ON)

# Core is a git submodule. Its own tests, benchmarks and examples are not built here: core's CI
# runs them. Its options are set as normal variables, which its option() calls keep (CMP0077).
if(NOT EXISTS "${PROJECT_SOURCE_DIR}/external/core/CMakeLists.txt")
  message(FATAL_ERROR "external/core is empty. Run: git submodule update --init --recursive")
endif()
set(DC_BUILD_TESTS OFF)
set(DC_BUILD_BENCHMARKS OFF)
set(DC_BUILD_EXAMPLES OFF)
set(DC_BUILD_UI OFF)
# Only the core libraries that Keep uses. CMake adds the libraries that they need (dc_assets adds dc_db,
# and dc_server adds dc_client and dc_net).
set(DC_LIBRARIES "assets;server")
set(DC_WITH_FFMPEG OFF)
set(DC_WITH_SERVER ${KEEP_BUILD_SERVER})
add_subdirectory(external/core EXCLUDE_FROM_ALL)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake" "${PROJECT_SOURCE_DIR}/external/core/cmake")
include(KeepDependencies)
include(KeepLibrary)

if(KEEP_BUILD_TESTS)
  enable_testing()
  include(GoogleTest)
endif()

# The server settings of the dc_db tests: the Keep tests run on the same test servers.
add_library(keep_test_support INTERFACE)
target_include_directories(keep_test_support INTERFACE
  "${PROJECT_SOURCE_DIR}/external/core/libs/db/tests"
  "${PROJECT_SOURCE_DIR}/external/core/libs/assets/tests")

add_subdirectory(libs/keep_api)
add_subdirectory(libs/keep_server)
if(KEEP_BUILD_SERVER)
  add_subdirectory(server)
  add_subdirectory(cli)
endif()
