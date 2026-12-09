# SPDX-License-Identifier: GPL-3.0-or-later
# Helper that adds one Keep library with its tests and benchmarks.

# keep_add_library(<name> SOURCES <files...> [DEPS <targets...>] [PRIVATE_DEPS <targets...>]
#                  [TESTS <files...>] [TEST_DEPS <targets...>]
#                  [BENCHMARKS <files...>] [BENCH_DEPS <targets...>])
# Makes the target <name> and the alias deckcast::<name>. When KEEP_BUILD_TESTS is ON, it also
# makes the test executable <name>_tests (CTest label "unit", resource lock "database_servers").
# When KEEP_BUILD_BENCHMARKS is ON, it makes the Google Benchmark executable <name>_bench.
function(keep_add_library name)
  cmake_parse_arguments(ARG "" "" "SOURCES;DEPS;PRIVATE_DEPS;TESTS;TEST_DEPS;BENCHMARKS;BENCH_DEPS" ${ARGN})
  set(target ${name})

  add_library(${target} ${ARG_SOURCES})
  add_library(deckcast::${name} ALIAS ${target})
  target_include_directories(${target}
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_compile_features(${target} PUBLIC cxx_std_20)
  target_link_libraries(${target} PUBLIC ${ARG_DEPS} PRIVATE ${ARG_PRIVATE_DEPS})
  dc_set_warnings(${target})

  if(KEEP_BUILD_TESTS AND ARG_TESTS)
    add_executable(${target}_tests ${ARG_TESTS})
    target_link_libraries(${target}_tests PRIVATE ${target} ${ARG_TEST_DEPS} keep_test_support GTest::gtest_main)
    dc_set_warnings(${target}_tests)
    gtest_discover_tests(${target}_tests PROPERTIES LABELS unit RESOURCE_LOCK database_servers)
  endif()

  if(KEEP_BUILD_BENCHMARKS AND ARG_BENCHMARKS)
    add_executable(${target}_bench ${ARG_BENCHMARKS})
    target_link_libraries(${target}_bench PRIVATE ${target} ${ARG_BENCH_DEPS} benchmark::benchmark_main)
    dc_set_warnings(${target}_bench)
  endif()
endfunction()
