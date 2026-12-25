# SPDX-License-Identifier: GPL-3.0-or-later
# keepctl: the command-line client of Keep.

add_executable(keepctl src/main.cpp)
target_link_libraries(keepctl PRIVATE deckcast::keep_api deckcast::client)
dc_set_warnings(keepctl)
# The About data for --version and --licenses. See external/core/docs/about.md.
dc_add_about(keepctl
  FUNCTION dc::keep::about_info
  PRODUCT "DeckCast Keep (keepctl)"
  VERSION ${PROJECT_VERSION}
  DESCRIPTION "Asset management client"
  REPOSITORY https://github.com/deckcast/keep
  LICENSE GPL-3.0-or-later
  LICENSE_FILE ${PROJECT_SOURCE_DIR}/LICENSE)
# The app icon in the Windows program file. See external/core/docs/app-icons.md.
dc_add_app_icon(keepctl PRODUCT keep CONSOLE)
install(TARGETS keepctl RUNTIME DESTINATION bin)
