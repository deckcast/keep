// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The HTTP routes of keepd. See docs/api.md.

#include <deckcast/keep/service.hpp>

#include <trantor/utils/ConcurrentTaskQueue.h>

#include <cstdint>

namespace dc::keep::server {

/// Registers all routes of the API with Drogon. The handlers run on the worker queue, because
/// they wait for the database; the HTTP threads only read requests and send responses. A JSON body
/// larger than max_json_bytes gets status 413; only the parts of an upload can be larger.
void register_routes(Service& service, trantor::ConcurrentTaskQueue& workers, std::uint64_t max_json_bytes,
                     std::uint64_t max_upload_bytes);

}  // namespace dc::keep::server
