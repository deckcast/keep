// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#include <deckcast/keep/tokens.hpp>

namespace dc::keep {

/// The name of the service is also the start of the tokens.
server::TokenStore token_store() {
    return server::TokenStore("keep");
}

/// Keeps the host as the subject of the token.
Result<std::string> create_token(db::Connection& connection, std::string_view name, Role role,
                                 std::optional<assets::HostId> host) {
    if (role == Role::host && !host) {
        return Error{ErrorCode::invalid_argument, "A host token needs a host."};
    }
    return token_store().create(connection, name, to_string(role), host.value_or(0));
}

}  // namespace dc::keep
