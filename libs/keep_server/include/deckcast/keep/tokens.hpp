// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The database schema of keepd and its access tokens. dc_server keeps the tokens.

#include <deckcast/assets/types.hpp>
#include <deckcast/base/result.hpp>
#include <deckcast/db/connection.hpp>
#include <deckcast/keep/api.hpp>
#include <deckcast/server/tokens.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace dc::keep {

/// The module name of the Keep tables in the shared database.
inline constexpr std::string_view keep_module = "keep";

/// Makes or updates the tables of Keep and of dc_server. Run it after AssetStore::open(), which
/// makes the asset tables.
[[nodiscard]] Result<void> install_keep_schema(db::Connection& connection);

/// Gives the tokens of Keep. Each token starts with "keep_".
[[nodiscard]] server::TokenStore token_store();

/// Makes a token and gives its secret. The secret is shown once; the database keeps its hash.
/// A host token needs a host ID.
[[nodiscard]] Result<std::string> create_token(db::Connection& connection, std::string_view name, Role role,
                                               std::optional<assets::HostId> host = {});

}  // namespace dc::keep
