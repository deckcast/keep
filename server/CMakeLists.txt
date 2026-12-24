# SPDX-License-Identifier: GPL-3.0-or-later
# keepd: the Keep server. It connects the handlers of keep_server to Drogon.

add_executable(keepd
  src/http.cpp
  src/main.cpp)
target_link_libraries(keepd PRIVATE deckcast::keep_server Drogon::Drogon)
dc_set_warnings(keepd)
# The About data for --version and --licenses. See external/core/docs/about.md.
dc_add_about(keepd
  FUNCTION dc::keep::about_info
  PRODUCT "DeckCast Keep (keepd)"
  VERSION ${PROJECT_VERSION}
  DESCRIPTION "Asset server"
  REPOSITORY https://github.com/deckcast/keep
  LICENSE GPL-3.0-or-later
  LICENSE_FILE ${PROJECT_SOURCE_DIR}/LICENSE)
# The app icon in the Windows program file. See external/core/docs/app-icons.md.
dc_add_app_icon(keepd PRODUCT keep CONSOLE)
install(TARGETS keepd RUNTIME DESTINATION bin)

# The tests of the routes. They start Drogon on a free port of this computer.
if(KEEP_BUILD_TESTS)
  add_executable(keepd_tests
    src/http.cpp
    tests/http_test.cpp)
  target_include_directories(keepd_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/libs/keep_server/tests)
  target_link_libraries(keepd_tests PRIVATE
    deckcast::keep_server keep_test_support Drogon::Drogon GTest::gtest_main)
  dc_set_warnings(keepd_tests)
  gtest_discover_tests(keepd_tests PROPERTIES LABELS unit)
endif()
