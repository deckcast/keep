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
install(TARGETS keepd RUNTIME DESTINATION bin)
