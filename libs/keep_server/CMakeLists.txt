# SPDX-License-Identifier: GPL-3.0-or-later
# keep_server: the parts of keepd that need no web server: tokens, the store pool,
# the handlers and the routes.

keep_add_library(keep_server
  SOURCES
    src/jobs.cpp
    src/pool.cpp
    src/routes.cpp
    src/runner.cpp
    src/schema.cpp
    src/service.cpp
    src/settings.cpp
    src/tokens.cpp
    src/uploads.cpp
  DEPS
    deckcast::keep_api
    deckcast::server
  PRIVATE_DEPS
    deckcast::client
  TESTS
    tests/jobs_test.cpp
    tests/pool_test.cpp
    tests/routes_test.cpp
    tests/service_test.cpp
    tests/settings_test.cpp
    tests/tokens_test.cpp
    tests/uploads_test.cpp
  BENCHMARKS
    bench/keep_server_bench.cpp
  BENCH_DEPS
    keep_test_support
    GTest::gtest)
