# Keep HTTP API reference (version 1)

This document gives the API of `keepd` in phase K1. The design is in [design.md](design.md).

## 1 General rules

1. All paths start with `/api/v1`.
2. The request and response bodies are JSON in UTF-8. The content of a file is the only exception.
3. Times are in milliseconds since 1970-01-01 (UTC).
4. IDs are the database IDs. Each host, storage and asset also has a UUID.
5. Each request, except `GET /status`, must have the header `Authorization: Bearer keep_...`.

## 2 Tokens and roles

An admin makes a token with `keepd --create-token NAME --role ROLE`. See [server.md](server.md). The database keeps only the SHA-256 hash of the token. Keep the token secret.

| Role | Permissions |
| --- | --- |
| `reader` | All queries, `POST /resolve`, `GET /changes` and downloads. |
| `editor` | The permissions of `reader`. In phase K2, also uploads and changes to assets. |
| `admin` | All operations. |
| `host` | The permissions of `reader`, and `PUT` of the mounts of its own host. |

## 3 Errors

An error has an HTTP status and this body:

```json
{"code": "not_found", "message": "The asset does not exist."}
```

| Code | HTTP status | Cause |
| --- | --- | --- |
| `unauthorized` | 401 | The token is missing, unknown or revoked. |
| `forbidden` | 403 | The role of the token does not permit the operation. |
| `invalid_argument`, `parse` | 400 | A parameter, an ID in the path or the body is not correct. |
| `not_found` | 404 | The object does not exist, or no replica of the file is readable. |
| `conflict` | 409 | The operation conflicts with the data, or no database connection was free for 10 s. |
| `range_not_satisfiable` | 416 | The `Range` starts after the end of the file. The body has `size`. |
| `unsupported` | 501 | The operation comes in a later phase (for example, the download of a bundle). |
| `io`, `internal` | 500 | A disk or database error. |

## 4 Endpoints

### 4.1 Status

`GET /status` needs no token.

```json
{"service": "keep", "api": 1, "host": 3, "host_uuid": "6f1c..."}
```

`host` is the host ID of the Keep server in the database.

### 4.2 Assets and files

| Request | Role | Result |
| --- | --- | --- |
| `GET /assets` | reader | `{"items": [asset...], "next_after": id or null}` |
| `GET /assets/{id}` | reader | The asset with `files`. Each file has `replicas`. |
| `GET /files/{id}` | reader | The file with `replicas`. |

The parameters of `GET /assets`:

| Parameter | Meaning |
| --- | --- |
| `q` | Text that the title must contain. Case is ignored. |
| `kind` | `audio`, `video`, `image`, `graphics`, `document`, `data` or `other`. |
| `state` | `active`, `archived` or `deleted`. |
| `storage` | Only assets with a replica on this storage ID. |
| `after` | Only assets with a higher ID. Use the `next_after` of the previous page. |
| `limit` | The number of assets on the page: 0 to 500. The default is 100. |

When `next_after` is `null`, the page is the last page.

### 4.3 Storages

| Request | Role | Result |
| --- | --- | --- |
| `GET /storages` | reader | `{"items": [storage...]}`. Each storage has `replica_count`. |
| `GET /storages/{id}` | reader | The storage with `mounts` on all hosts. |
| `POST /storages` | admin | Adds a storage. Status 201 and the new storage. |
| `PUT /storages/{id}` | admin | Changes a storage. Keys that are not in the body keep their values. |
| `POST /storages/{id}/prepare` | admin | Writes the marker file in the root of the mount of the Keep host, then checks the mounts. |

The body of a storage:

```json
{
  "name": "NAS library",
  "kind": "network",
  "purposes": ["library", "archive"],
  "priority": 100,
  "read_only": false,
  "owner_host": null,
  "quota_bytes": 0
}
```

`kind` is `local`, `network`, `removable` or `object`. `purposes` has one or more of `library`, `ingest`, `cache`, `archive` and `proxy`. A lower `priority` is used first.

### 4.4 Hosts and mounts

| Request | Role | Result |
| --- | --- | --- |
| `GET /hosts` | reader | `{"items": [host...]}` |
| `GET /hosts/{id}/mounts` | reader | `{"items": [mount...]}` |
| `PUT /hosts/{id}/mounts/{storage}` | admin, or a `host` token of this host | Sets the mount. Body: `{"root": "/mnt/library", "enabled": true}` |

A new mount, or a mount with a new root, has the state `unknown` until the host checks it.

### 4.5 Resolve

`POST /resolve` (reader) gives the path of each file on a host.

Request:

```json
{"host": 7, "files": [101, 102]}
```

Response:

```json
{"items": [
  {"file": 101, "path": "/mnt/library/a/b.flac", "replica": 5, "storage": 2},
  {"file": 102, "path": null, "sources": [{"replica": 9, "storage": 4}]}
]}
```

1. A request can have at most 1000 files.
2. When the host cannot read a replica of a file, `path` is `null`. Then `sources` gives the replicas on other storages. The host can download the file from Keep.
3. Resolve does not look at the disk of the host. It uses the mount states in the database.

### 4.6 Changes

`GET /changes?after=ID` (reader) gives the changes of the asset data after a change ID, at most 1000.

```json
{"items": [{"id": 41, "entity": "asset", "entity_id": 12, "type": 1, "changed_at_ms": 1796812504476, "origin": "keepd"}],
 "last": 41, "reload": false}
```

1. `type` is 1 (insert), 2 (update) or 3 (remove).
2. Send `last` as `after` in the next request.
3. When `reload` is `true`, the change log does not have all the changes after `after`. Read the data again.

### 4.7 Download

`GET /files/{id}/content` (reader) sends the content of the file.

1. Keep finds a replica that its own host can read, and makes sure that the file exists.
2. The response has `Content-Type` (the media type of the file), `Content-Length`, `Accept-Ranges: bytes`, `ETag` and `Last-Modified`.
3. `Range: bytes=FIRST-LAST`, `bytes=FIRST-` and `bytes=-COUNT` give status 206 and `Content-Range`. A list of ranges is ignored: the response is the full file.
4. With `If-Range`, Keep sends the range only when the value is the same as the `ETag`. Otherwise it sends the full file.
5. When the Keep host cannot read a replica, the status is 404. Use `POST /resolve` to find the sources.

The `ETag` is the BLAKE3 hash of the file when the hash is known. Otherwise it is the size and the modification time. Phase K2 adds the BLAKE3 hashes and the `Repr-Digest` header.

### 4.8 Mount check

`POST /check-mounts` (admin) checks the mounts of the Keep host now and gives the states:

```json
{"items": [{"storage": 2, "state": "online", "message": ""}]}
```

`keepd` also does this check each 60 s (the setting `check_mounts_seconds`).
