// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// Resumable uploads with the tus 1.0 protocol, without the HTTP layer. An upload writes its parts
/// to "<ingest root>/.deckcast-uploads/<uuid>.part" on the Keep host. When the last part arrives,
/// Keep computes the hash, moves the file to its path on the ingest storage and adds the asset, the
/// file and the replica. See docs/design.md, section 4.4, and docs/api.md, "Uploads".

#include <deckcast/assets/types.hpp>
#include <deckcast/base/result.hpp>
#include <deckcast/keep/pool.hpp>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dc::keep {

/// The state of an upload.
enum class UploadState : std::uint8_t {
    open = 1,     ///< Waits for more parts.
    done = 2,     ///< All parts arrived and the asset has the file.
    failed = 3,   ///< The hash was different, or the file could not be added. The message tells why.
    expired = 4,  ///< No part arrived for the expiry time, or the client ended the upload.
};

/// Gives the name of an upload state: "open", "done", "failed" or "expired".
[[nodiscard]] const char* to_string(UploadState state) noexcept;

/// The metadata of an upload, from the header Upload-Metadata.
struct UploadMetadata {
    std::string filename;                               ///< The file name, without folders. Required.
    std::optional<assets::AssetKind> kind;              ///< The kind of a new asset. Default: from the extension.
    std::string title;                                  ///< The title of a new asset. Default: the file name.
    std::optional<assets::AssetId> asset;               ///< Adds the file to this asset in place of a new asset.
    assets::FileRole role{assets::FileRole::original};  ///< The role of the file.
    std::string name;                                   ///< The name of a sidecar file, or empty.
    std::string media_type;                             ///< The MIME type. Default: from the extension.
    std::string hash;                                   ///< The BLAKE3 hash that the client computed, or empty.
    std::optional<assets::StorageId> storage;  ///< The ingest storage. Default: the first one on the Keep host.
};

/// Reads the header Upload-Metadata: pairs of a key and a base64 value, separated by commas. Gives
/// ErrorCode::invalid_argument for a bad header, an unknown value or a missing file name.
[[nodiscard]] Result<UploadMetadata> parse_upload_metadata(std::string_view header);

/// Gives the metadata as a JSON object.
[[nodiscard]] nlohmann::json to_json(const UploadMetadata& metadata);

/// One upload.
struct Upload {
    std::int64_t id{0};                    ///< The database key.
    std::string uuid;                      ///< The ID in the URL of the upload.
    assets::StorageId storage{0};          ///< The ingest storage.
    std::uint64_t length{0};               ///< The size of the whole file.
    std::uint64_t offset{0};               ///< The bytes that arrived.
    UploadMetadata metadata;               ///< The metadata.
    UploadState state{UploadState::open};  ///< The state.
    std::int64_t token{0};                 ///< The token that made the upload.
    std::optional<assets::AssetId> asset;  ///< The asset of a finished upload.
    std::optional<assets::FileId> file;    ///< The file of a finished upload.
    std::string message;                   ///< Why the upload failed, or empty.
    std::int64_t created_ms{0};            ///< When the upload was made, in ms since 1970.
    std::int64_t updated_ms{0};            ///< When the last part arrived.
    std::int64_t expires_ms{0};            ///< When an open upload expires.
};

/// Gives an upload as JSON. See docs/api.md.
[[nodiscard]] nlohmann::json to_json(const Upload& upload);

/// The settings of the uploads.
struct UploadSettings {
    std::uint64_t max_size{0};               ///< The largest file, in bytes. 0: no limit.
    std::int64_t expire_ms{24LL * 3600000};  ///< An upload with no new part for this time expires.
};

/// The uploads of one Keep host. Safe to use from many threads.
class Uploads {
public:
    /// Uses the pool and the host of the Keep server.
    Uploads(StorePool& pool, assets::HostId self, UploadSettings settings = {});

    /// Makes an upload of a file with the length. Picks the ingest storage and makes the empty part
    /// file. A length of 0 finishes the upload at once.
    [[nodiscard]] Result<Upload> create(std::int64_t token, std::uint64_t length, const UploadMetadata& metadata);

    /// Finds an upload by its UUID. A token that did not make it gives ErrorCode::not_found, unless
    /// all is true (admin).
    [[nodiscard]] Result<Upload> find(std::string_view uuid, std::int64_t token, bool all = false);

    /// Gives the uploads of a token, or of all tokens, newest first.
    [[nodiscard]] Result<std::vector<Upload>> list(std::int64_t token, bool all, int limit = 100);

    /// Adds a part at the offset. The offset must be the current offset of the upload, else the
    /// result is ErrorCode::conflict. When the part completes the file, finishes the upload. Gives
    /// the upload after the part.
    [[nodiscard]] Result<Upload> append(std::string_view uuid, std::int64_t token, bool all, std::uint64_t offset,
                                        std::span<const std::byte> data);

    /// Ends an open upload and removes its part file.
    [[nodiscard]] Result<void> terminate(std::string_view uuid, std::int64_t token, bool all);

    /// Ends the open uploads with no new part since the expiry time, and removes their part files.
    /// Gives the number of expired uploads.
    [[nodiscard]] Result<std::int64_t> expire(std::int64_t now_ms);

    /// Gives the settings.
    [[nodiscard]] const UploadSettings& settings() const noexcept { return settings_; }

private:
    /// Gives the root of the online mount of the storage on the Keep host.
    [[nodiscard]] Result<std::filesystem::path> root_of(assets::AssetStore& store, assets::StorageId storage);

    /// Gives the lock of one upload, so that two parts of one upload do not write at once.
    [[nodiscard]] std::shared_ptr<std::mutex> lock_of(const std::string& uuid);

    /// Computes the hash, moves the file and adds the rows. Sets the state to done or failed.
    [[nodiscard]] Result<Upload> finish(assets::AssetStore& store, Upload upload, const std::filesystem::path& part);

    StorePool& pool_;
    assets::HostId self_;
    UploadSettings settings_;
    std::mutex locks_mutex_;
    std::map<std::string, std::weak_ptr<std::mutex>, std::less<>> locks_;
};

/// The name of the folder of the part files, in the root of the ingest storage.
inline constexpr std::string_view upload_folder = ".deckcast-uploads";

}  // namespace dc::keep
