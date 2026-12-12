// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The DeckCast authors
#pragma once

/// @file
/// The request handlers of keepd, without the HTTP layer: each handler takes the parsed request
/// and gives a status and a JSON body. keepd connects them to Drogon. The tests call them directly.
/// See docs/api.md.

#include <deckcast/assets/types.hpp>
#include <deckcast/base/types.hpp>
#include <deckcast/keep/api.hpp>
#include <deckcast/keep/pool.hpp>

#include <cstddef>
#include <span>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace dc::keep {

class JobRunner;
class Uploads;

/// The answer of a handler: an HTTP status and a JSON body.
struct Reply {
    int status{200};      ///< The HTTP status.
    nlohmann::json body;  ///< The body.
};

/// The query parameters of a request, by name.
using Params = std::map<std::string, std::string, std::less<>>;

/// Who sent a request: the token that it showed.
struct Caller {
    s64 token{0};                        ///< The token ID.
    std::string name;                    ///< The name of the token.
    Role role{Role::reader};             ///< What the token permits.
    std::optional<assets::HostId> host;  ///< The host of a host token.
};

/// The plan of a download: the file to send and the part of it.
struct Download {
    std::string path;          ///< The absolute path on the Keep host, in UTF-8.
    u64 size{0};               ///< The size of the whole file.
    u64 offset{0};             ///< The first byte to send.
    u64 length{0};             ///< The number of bytes to send.
    bool partial{false};       ///< True for a range: status 206.
    std::string etag;          ///< The entity tag: the hash, or the size and time.
    std::string content_hash;  ///< The hash of the file ("blake3:..."), or empty.
    std::string media_type;    ///< The MIME type, or application/octet-stream.
    s64 mtime{0};              ///< The modification time, in seconds since 1970.
};

/// The handlers of keepd.
class Service {
public:
    /// Uses the pool, and the host ID of the Keep server for resolve and mount checks.
    Service(StorePool& pool, assets::HostId self, std::string host_uuid);

    /// Checks an Authorization header ("Bearer keep_..."). A missing, unknown or revoked token
    /// gives a reply with status 401.
    [[nodiscard]] std::variant<Caller, Reply> authenticate(std::string_view authorization);

    /// Gives a reply with status 403 when the caller does not have the needed role, or no value.
    [[nodiscard]] static std::optional<Reply> require(const Caller& caller, Role need);

    /// GET /status: the API version and the host of the server. No token is necessary.
    [[nodiscard]] Reply status() const;

    /// GET /assets: one page of assets. Parameters: q, kind, state, storage, after, limit.
    [[nodiscard]] Reply list_assets(const Caller& caller, const Params& params);

    /// GET /assets/{id}: the asset, its files and their replicas.
    [[nodiscard]] Reply get_asset(const Caller& caller, assets::AssetId id);

    /// GET /files/{id}: the file and its replicas.
    [[nodiscard]] Reply get_file(const Caller& caller, assets::FileId id);

    /// GET /storages: all storages with the number of their replicas.
    [[nodiscard]] Reply list_storages(const Caller& caller);

    /// GET /storages/{id}: one storage with its mounts.
    [[nodiscard]] Reply get_storage(const Caller& caller, assets::StorageId id);

    /// POST /storages: adds a storage (admin).
    [[nodiscard]] Reply add_storage(const Caller& caller, std::string_view body);

    /// PUT /storages/{id}: changes a storage (admin). Keys that are missing keep their values.
    [[nodiscard]] Reply update_storage(const Caller& caller, assets::StorageId id, std::string_view body);

    /// POST /storages/{id}/prepare: writes the marker in the root of the mount of the Keep host (admin).
    [[nodiscard]] Reply prepare_storage(const Caller& caller, assets::StorageId id);

    /// GET /hosts: all hosts.
    [[nodiscard]] Reply list_hosts(const Caller& caller);

    /// GET /hosts/{id}/mounts: the mounts of a host.
    [[nodiscard]] Reply host_mounts(const Caller& caller, assets::HostId host);

    /// PUT /hosts/{id}/mounts/{storage}: sets a mount (admin, or the host itself).
    [[nodiscard]] Reply set_mount(const Caller& caller, assets::HostId host, assets::StorageId storage,
                                  std::string_view body);

    /// POST /resolve: {"host": id, "files": [ids]} gives the path of each file on the host, or
    /// its sources. At most 1000 files.
    [[nodiscard]] Reply resolve(const Caller& caller, std::string_view body);

    /// GET /changes?after=: the changes of the module "assets" after an ID, at most 1000.
    [[nodiscard]] Reply changes(const Caller& caller, const Params& params);

    /// GET /files/{id}/content: plans a download from a replica that the Keep host can read. A
    /// Range header gives part of the file. Errors come as a reply.
    [[nodiscard]] std::variant<Download, Reply> download(const Caller& caller, assets::FileId id,
                                                         std::string_view range);

    /// Checks the mounts of the Keep host, and tells the pool. keepd runs it each 60 s.
    [[nodiscard]] Reply check_mounts();

    /// Connects the job runner and the uploads. Without them, the job and upload handlers give 501.
    void attach(JobRunner* runner, Uploads* uploads) noexcept;

    /// GET /jobs: one page of jobs, newest first. Parameters: state, kind, storage, before, limit.
    [[nodiscard]] Reply list_jobs(const Caller& caller, const Params& params);

    /// GET /jobs/{id}: one job.
    [[nodiscard]] Reply get_job(const Caller& caller, s64 id);

    /// POST /jobs: {"kind": "scan" or "hash", "storage": id, "options": {...}} adds a job (admin).
    [[nodiscard]] Reply add_job(const Caller& caller, std::string_view body);

    /// POST /jobs/{id}/cancel: stops a queued or running job (admin).
    [[nodiscard]] Reply cancel_job(const Caller& caller, s64 id);

    /// POST /uploads: makes an upload from the headers Upload-Length and Upload-Metadata (editor).
    /// The reply has status 201 and the upload as JSON.
    [[nodiscard]] Reply create_upload(const Caller& caller, std::string_view length, std::string_view metadata);

    /// HEAD /uploads/{id} and GET /uploads/{id}: the upload, with its offset.
    [[nodiscard]] Reply get_upload(const Caller& caller, std::string_view uuid);

    /// GET /uploads: the uploads of the token, or of all tokens for an admin.
    [[nodiscard]] Reply list_uploads(const Caller& caller, const Params& params);

    /// PATCH /uploads/{id}: adds a part at the offset of the header Upload-Offset. The content type
    /// must be application/offset+octet-stream. The reply has status 204 and the upload as JSON.
    [[nodiscard]] Reply patch_upload(const Caller& caller, std::string_view uuid, std::string_view offset,
                                     std::string_view content_type, std::span<const std::byte> data);

    /// DELETE /uploads/{id}: ends an open upload and removes its part file. Status 204.
    [[nodiscard]] Reply delete_upload(const Caller& caller, std::string_view uuid);

private:
    StorePool& pool_;
    assets::HostId self_;
    std::string host_uuid_;
    JobRunner* runner_{nullptr};
    Uploads* uploads_{nullptr};
};

/// The largest number of files in one POST /resolve.
inline constexpr usize max_resolve_files = 1000;

}  // namespace dc::keep
