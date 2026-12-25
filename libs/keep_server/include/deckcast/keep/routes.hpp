// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The routes of the Keep API: which path calls which handler, and what the caller needs for it. See docs/api.md.

#include <deckcast/base/types.hpp>
#include <deckcast/keep/pool.hpp>
#include <deckcast/keep/service.hpp>
#include <deckcast/server/server.hpp>

namespace dc::keep {

/// The limits of the uploads in the routes.
struct UploadLimits {
    u64 max_size{0};         ///< The largest upload, for the tus discovery. 0: no limit.
    u64 max_part{64 << 20};  ///< The largest part of one request.
};

/// Gives the routes, the roles and the token sign-in of Keep. The service and the pool must live longer than the
/// server that uses them.
[[nodiscard]] server::Api make_api(Service& service, StorePool& pool, const UploadLimits& limits = {});

}  // namespace dc::keep
