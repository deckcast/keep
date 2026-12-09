// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The types of the Keep HTTPS API and their JSON forms: the objects of dc_assets, errors, roles
/// and byte ranges. keepd, keepctl and the client use them. See docs/api.md.

#include <deckcast/assets/store.hpp>
#include <deckcast/assets/types.hpp>
#include <deckcast/base/result.hpp>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace dc::keep {

/// The prefix of all API paths.
inline constexpr std::string_view api_prefix = "/api/v1";

/// The version of the API in the status answer.
inline constexpr int api_version = 1;

/// What a token permits. Each role permits all that the roles before it permit, except host.
enum class Role : std::uint8_t {
    reader = 1,  ///< Queries and downloads.
    editor = 2,  ///< Also uploads and changes of assets and files.
    admin = 3,   ///< Also storages, mounts, hosts and tokens.
    host = 4,    ///< A playout engine or server: queries, downloads and its own mounts.
};

/// Gives the name of a role: "reader", "editor", "admin" or "host".
[[nodiscard]] const char* to_string(Role role) noexcept;

/// Reads a role name. An unknown name gives ErrorCode::invalid_argument.
[[nodiscard]] Result<Role> parse_role(std::string_view text);

/// Tells if a token with the role can do what the needed role permits.
[[nodiscard]] bool permits(Role have, Role need) noexcept;

/// Gives the HTTP status of an error code: 400, 404, 409, 501 or 500.
[[nodiscard]] int http_status(ErrorCode code) noexcept;

/// Gives the JSON body of an error: {"code": "not_found", "message": "..."}.
[[nodiscard]] nlohmann::json error_json(const Error& error);

/// Reads an asset kind name, for example "video".
[[nodiscard]] Result<assets::AssetKind> parse_asset_kind(std::string_view text);

/// Reads an asset state name, for example "archived".
[[nodiscard]] Result<assets::AssetState> parse_asset_state(std::string_view text);

/// Reads a storage kind name, for example "network".
[[nodiscard]] Result<assets::StorageKind> parse_storage_kind(std::string_view text);

/// Gives the purpose flags as a list of names, for example ["library", "cache"].
[[nodiscard]] nlohmann::json purposes_json(std::uint32_t purposes);

/// Reads a list of purpose names. An unknown name gives ErrorCode::invalid_argument.
[[nodiscard]] Result<std::uint32_t> parse_purposes(const nlohmann::json& list);

/// Gives the JSON form of a host.
[[nodiscard]] nlohmann::json to_json(const assets::Host& host);

/// Gives the JSON form of a storage.
[[nodiscard]] nlohmann::json to_json(const assets::Storage& storage);

/// Gives the JSON form of a mount.
[[nodiscard]] nlohmann::json to_json(const assets::Mount& mount);

/// Gives the JSON form of an asset.
[[nodiscard]] nlohmann::json to_json(const assets::Asset& asset);

/// Gives the JSON form of a file.
[[nodiscard]] nlohmann::json to_json(const assets::AssetFile& file);

/// Gives the JSON form of a replica.
[[nodiscard]] nlohmann::json to_json(const assets::Replica& replica);

/// Reads a storage from JSON. Missing keys keep the values of the base storage, so that the same
/// function serves a new storage and a change.
[[nodiscard]] Result<assets::Storage> storage_from_json(const nlohmann::json& json, assets::Storage base = {});

/// Reads the root and the enabled flag of a mount from JSON.
[[nodiscard]] Result<assets::Mount> mount_from_json(const nlohmann::json& json, assets::HostId host,
                                                    assets::StorageId storage);

/// A part of a file for a download.
struct ByteRange {
    std::uint64_t offset{0};  ///< The first byte.
    std::uint64_t length{0};  ///< The number of bytes.

    /// Compares all the fields.
    friend bool operator==(const ByteRange&, const ByteRange&) = default;
};

/// Reads an HTTP Range header (RFC 9110) for a file of a size. One range only: "bytes=0-99",
/// "bytes=100-" or "bytes=-100". An empty header gives no value (the whole file). A range that
/// starts after the end gives ErrorCode::conflict (status 416). Other forms, also many ranges, give
/// no value, as RFC 9110 permits.
[[nodiscard]] Result<std::optional<ByteRange>> parse_range(std::string_view header, std::uint64_t size);

}  // namespace dc::keep
