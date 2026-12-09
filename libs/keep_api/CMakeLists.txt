# SPDX-License-Identifier: GPL-3.0-or-later
# keep_api: the types of the Keep HTTPS API and their JSON forms. keepd, keepctl and the client use it.

keep_add_library(keep_api
  SOURCES
    src/api.cpp
  DEPS
    deckcast::assets
    nlohmann_json::nlohmann_json
  TESTS
    tests/api_test.cpp)
