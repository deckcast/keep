# SPDX-License-Identifier: GPL-3.0-or-later
# keepd: the Keep server. It connects the handlers of keep_server to Drogon.

add_executable(keepd
  src/http.cpp
  src/main.cpp)
target_link_libraries(keepd PRIVATE deckcast::keep_server Drogon::Drogon)
dc_set_warnings(keepd)
install(TARGETS keepd RUNTIME DESTINATION bin)
