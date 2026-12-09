# SPDX-License-Identifier: GPL-3.0-or-later
# keepctl: the command-line client of Keep.

add_executable(keepctl src/main.cpp)
target_link_libraries(keepctl PRIVATE deckcast::keep_api Drogon::Drogon)
dc_set_warnings(keepctl)
install(TARGETS keepctl RUNTIME DESTINATION bin)
