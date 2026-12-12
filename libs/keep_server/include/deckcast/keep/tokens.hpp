// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// Access tokens of Keep, in the module "keep" of the shared database. Keep keeps only the SHA-256
/// hash of each token. See docs/api.md, "Authentication".

#include <deckcast/assets/types.hpp>
#include <deckcast/base/result.hpp>
#include <deckcast/base/types.hpp>
#include <deckcast/db/connection.hpp>
#include <deckcast/keep/api.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dc::keep {

/// The name of the schema module of Keep.
inline constexpr std::string_view keep_module = "keep";

/// The start of each token, so that a person or a secret scanner can see what it is.
inline constexpr std::string_view token_prefix = "keep_";

/// One token, without its secret.
struct TokenInfo {
    s64 id{0};                           ///< The ID.
    std::string name;                    ///< A name for people, for example "Engine 1".
    Role role{Role::reader};             ///< What the token permits.
    std::optional<assets::HostId> host;  ///< The host of a host token.
    s64 created_ms{0};                   ///< When the token was made, in ms since 1970.
    s64 last_used_ms{0};                 ///< When the token was last used, to the minute.
    bool revoked{false};                 ///< True when an admin revoked the token.
};

/// Makes or changes the tables of the module "keep" to the current version.
[[nodiscard]] Result<void> install_keep_schema(db::Connection& connection);

/// Gives the SHA-256 of the text as 64 lower-case hexadecimal digits.
[[nodiscard]] std::string sha256_hex(std::string_view text);

/// Makes a token and gives its secret: "keep_" and 64 hexadecimal digits from the random source of
/// OpenSSL. The secret is not kept: show it one time. A host token needs a host.
[[nodiscard]] Result<std::string> create_token(db::Connection& connection, std::string_view name, Role role,
                                               std::optional<assets::HostId> host = {});

/// Finds the token of a secret. An unknown or revoked token gives ErrorCode::not_found. Sets the
/// last use when it is more than a minute old.
[[nodiscard]] Result<TokenInfo> check_token(db::Connection& connection, std::string_view secret);

/// Revokes a token. The row stays, for the record.
[[nodiscard]] Result<void> revoke_token(db::Connection& connection, s64 id);

/// Gives all tokens, ordered by ID.
[[nodiscard]] Result<std::vector<TokenInfo>> tokens(db::Connection& connection);

}  // namespace dc::keep
