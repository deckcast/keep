// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The settings of keepd: a JSON file. See docs/server.md.

#include <deckcast/base/result.hpp>
#include <deckcast/base/types.hpp>
#include <deckcast/server/settings.hpp>

#include <filesystem>
#include <string>
#include <string_view>

namespace dc::keep {

/// The default port of keepd.
inline constexpr u16 default_port = 8640;

/// The settings of keepd: those of each DeckCast server, and those of Keep.
struct ServerSettings : server::ServerSettings {
    std::filesystem::path database;    ///< The database profile file. Empty gives db::find_profile().
    std::string host_name;             ///< The name of the Keep host. Empty gives the computer name.
    int check_mounts_seconds{60};      ///< The time between two mount checks.
    u32 job_threads{2};                ///< The threads that run jobs. Each uses one database connection.
    int scan_every_minutes{60};        ///< The time between two scheduled scans of a storage. 0: none.
    int hash_every_hours{24};          ///< The time between two scheduled hash jobs of a storage. 0: none.
    int verify_age_days{30};           ///< A hash job checks replicas that were verified before this age.
    u64 upload_max_bytes{0};           ///< The largest upload. 0: no limit.
    u64 upload_chunk_bytes{64 << 20};  ///< The largest part of one PATCH request of an upload.
    int upload_expire_hours{24};       ///< An upload with no new part for this time expires.

    /// Sets the port of keepd.
    ServerSettings() { port = default_port; }
};

/// Reads the settings from JSON. Missing keys keep their defaults; unknown keys give an error, so
/// that a spelling mistake is not ignored.
[[nodiscard]] Result<ServerSettings> parse_settings(std::string_view json);

/// Reads the settings from a file.
[[nodiscard]] Result<ServerSettings> load_settings(const std::filesystem::path& file);

}  // namespace dc::keep
