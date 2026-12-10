// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The settings of keepd, from the file keepd.json. See docs/server.md.

#include <deckcast/base/result.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace dc::keep {

/// The default TCP port of keepd.
inline constexpr std::uint16_t default_port = 8640;

/// The settings of keepd.
struct ServerSettings {
    std::string listen{"127.0.0.1"};   ///< The address to listen on.
    std::uint16_t port{default_port};  ///< The TCP port.
    std::filesystem::path tls_cert;    ///< The certificate file (PEM). Empty gives plain HTTP.
    std::filesystem::path tls_key;     ///< The private key file (PEM).
    /// Plain HTTP on an address that is not loopback, for keepd behind a TLS proxy. Without it,
    /// check_settings() refuses plain HTTP on such an address.
    bool allow_plain_http{false};
    std::size_t io_threads{0};                   ///< The HTTP threads. 0 gives one for each CPU.
    std::size_t workers{8};                      ///< The database connections and worker threads.
    std::filesystem::path database;              ///< The database profile file. Empty gives db::find_profile().
    std::string host_name;                       ///< The name of the Keep host. Empty gives the computer name.
    int check_mounts_seconds{60};                ///< The time between two mount checks.
    std::uint64_t max_body_bytes{1 << 20};       ///< The largest JSON request body.
    std::size_t job_threads{2};                  ///< The threads that run jobs. Each uses one database connection.
    int scan_every_minutes{60};                  ///< The time between two scheduled scans of a storage. 0: none.
    int hash_every_hours{24};                    ///< The time between two scheduled hash jobs of a storage. 0: none.
    int verify_age_days{30};                     ///< A hash job checks replicas that were verified before this age.
    std::uint64_t upload_max_bytes{0};           ///< The largest upload. 0: no limit.
    std::uint64_t upload_chunk_bytes{64 << 20};  ///< The largest part of one PATCH request of an upload.
    int upload_expire_hours{24};                 ///< An upload with no new part for this time expires.
};

/// Reads the settings from JSON. Missing keys keep their defaults; unknown keys give an error, so
/// that a spelling mistake is not ignored.
[[nodiscard]] Result<ServerSettings> parse_settings(std::string_view json);

/// Tells if the address is a loopback address: 127.x.x.x, ::1 or localhost.
[[nodiscard]] bool is_loopback(std::string_view address) noexcept;

/// Checks the settings together: TLS needs both files, and plain HTTP needs a loopback address
/// or allow_plain_http.
[[nodiscard]] Result<void> check_settings(const ServerSettings& settings);

/// Reads the settings from a file.
[[nodiscard]] Result<ServerSettings> load_settings(const std::filesystem::path& file);

}  // namespace dc::keep
