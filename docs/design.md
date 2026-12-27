# DeckCast Keep design

Status: phases K1 and K2 are done. The desktop client, copy plans, object storage and backups are not ready. See [section 9](#9-phases).

DeckCast Keep is the asset server of the DeckCast suite, and its management client. Keep finds, sends, receives and catalogues audio, video and other asset files that are on many storages: NAS shares, disks of playout servers, engine caches and S3 object storage. Keep also runs the scheduled backups of the station database and its assets. Keep uses the core library `dc_assets`, which implements the [asset storage specification](https://github.com/deckcast/core/blob/main/docs/specs/asset-storage.md) of core. Read that specification first: this document uses its terms (host, storage, mount, asset, file, replica, resolve).

## 1 Scope

### 1.1 Goals

1. **Queries.** Give the assets, files, replicas, storages, mounts and hosts over an HTTPS API, with search, filters and paging.
2. **Downloads.** Send the content of a file to a host that cannot mount the storage, with range requests and a hash, so that a stopped download can continue and each copy is verified.
3. **Uploads.** Receive new files, with resumable uploads for large video files, and register them as assets.
4. **Cataloguing.** Scan storages, register new files, find moved and missing files, compute hashes, and run the copy plans that fill the caches of the playout engines.
5. **Object storage.** Read and write replicas in S3 and S3-compatible buckets, and send them to hosts that have no S3 credentials (section 16 of the specification).
6. **Backups.** Back up the database and the assets on a schedule to a local, network, removable or S3 storage, keep them for a set time, and restore them (section 17 of the specification).
7. **Management.** Give people a client to see the storages, the mount states of each host, the assets and their copies, and the jobs.
8. Run headless on Linux (also in a container on a NAS), on Windows as a service, and on macOS.

### 1.2 Non-goals

1. Scheduling and rundowns. The station server does this. It asks Keep for files.
2. Media conversion. Keep calls `dc_media` for house and proxy files in phase K4, but it does not define formats. The channel settings of the station server do.
3. Public web access. Keep serves the hosts and the staff of a station, not listeners or viewers.

## 2 Components

```mermaid
flowchart LR
    subgraph KEEPHOST["Host: Keep server (NAS, station server or own computer)"]
        API["keepd<br/>HTTPS API"]
        JOBS["Job runner<br/>scan, hash, copy, convert"]
        API --- JOBS
    end
    DB[("Shared DeckCast database<br/>module assets")]
    NAS[/"Storages mounted on the Keep host<br/>NAS media, archive, ingest, proxy"/]
    CLIENT["keep (desktop client, dc_ui)"]
    CLI["keepctl (command line)"]
    ENGINE["Playout engines<br/>radio, Roll (TV)"]
    STATION["Station server"]
    FLOOR["Floor, Air, Label, Dub"]

    API -- "dc_assets over dc_db" --> DB
    JOBS --> NAS
    CLIENT -- "HTTPS" --> API
    CLI -- "HTTPS" --> API
    ENGINE -- "HTTPS: download to cache" --> API
    STATION -- "HTTPS: queries, copy plans" --> API
    FLOOR -- "dc_assets: resolve on own mounts" --> DB
```

| Component | Program | Contents |
| --- | --- | --- |
| Server | `keepd` | The HTTPS API, the job runner and the mount checks of its own host. A service (systemd, Windows service, launchd) or a container. |
| Desktop client | `keep` | The management window, built with `dc_ui`. It uses only the HTTPS API. |
| Command line | `keepctl` | The same operations as the client, for scripts and for a NAS shell. |
| Library | `libs/keep_api` | The API types, the JSON forms and the HTTP client, shared by the client and `keepctl`. |

The programs of the suite that can mount the storages (Floor, Air, Label, Dub) do not need Keep: they resolve files with `dc_assets` directly. Keep serves the hosts that cannot mount a storage, and it does the cataloguing work for all hosts.

## 3 Deployment

1. **One computer.** `keepd` runs beside Air or Floor, with SQLite. The client manages the storages. Downloads are not necessary.
2. **NAS.** `keepd` runs in a container on the NAS, next to the files, with the central database on a server. Scans and hashes read local disks, not the network.
3. **Station.** `keepd` runs on the station server or on its own computer. Engines in other buildings download through it. More than one `keepd` can run: each one is a host with its own mounts, and a server takes a job with a compare-and-set update of its state, so that two servers do not run the same job.

## 4 HTTPS API

All paths start with `/api/v1`. The bodies are JSON (UTF-8), except the content of files. Times are in ms since 1970 (UTC). IDs are the database IDs; each object also has its UUID.

### 4.1 Authentication

| Client | Method |
| --- | --- |
| People (client, `keepctl`) | In K1, an admin makes a token for each person with `keepd --create-token`. Phase K2 adds `POST /api/v1/session` with a user name and password, and OpenID Connect comes later. The answer is a session token for the `Authorization: Bearer` header. |
| Hosts (engines, station server) | A host token: a random 256-bit value that an admin makes for a host. Keep keeps only its hash. An admin can revoke it. |

| Role | Can do |
| --- | --- |
| `reader` | Queries and downloads. |
| `editor` | Also uploads, and changes of assets and files. |
| `admin` | Also storages, mounts, hosts, tokens, users and jobs. |
| `host` | Queries, downloads, its own mount states and copy plans. |

Keep listens on HTTPS only, except on `127.0.0.1` for the one-computer deployment. A reverse proxy can end TLS in front of Keep.

### 4.2 Queries

| Method and path | Result |
| --- | --- |
| `GET /assets?q=&kind=&state=&storage=&after=&limit=` | Assets, with search on the title. `after` is the last ID of the previous page. The maximum `limit` is 500. |
| `GET /assets/{id}` | The asset, its files and the replicas of each file. |
| `GET /files/{id}` | The file and its replicas. |
| `GET /storages`, `GET /storages/{id}` | Storages, with the number and size of their replicas. |
| `GET /volumes`, `GET /volumes/{id}` | Volumes, with their members, the prefix of each channel, and the result of `check_volume()`. |
| `GET /hosts`, `GET /hosts/{id}/mounts` | Hosts and their mounts, with the state and the time of the last check. |
| `POST /resolve` | Body: a host ID and up to 1000 file IDs. Answer: for each file, the path on that host, or the sources when the host cannot read it. Uses `resolve_many()`. |
| `GET /changes?after=` | The changes of the module `assets` from the change log, so that a client can update its view. |

An error has the HTTP status and a body `{"code": "not_found", "message": "..."}`. The codes are the `ErrorCode` names of core.

| ErrorCode | HTTP status |
| --- | --- |
| `invalid_argument`, `parse` | 400 |
| `not_found` | 404 |
| `conflict` | 409 |
| `unsupported` | 501 |
| `io`, `internal` | 500 |

### 4.3 Downloads

`GET /files/{id}/content` sends the content of the file.

1. Keep resolves the file for its own host with `Verify::exists`. When it cannot read a replica, the answer is 404 with the sources.
2. The answer has `Content-Length`, `ETag` (the hash), `Repr-Digest` (RFC 9530) when the file has a BLAKE3 hash, and `Last-Modified`.
3. Keep supports `Range` and `If-Range`, so that a host can continue a stopped download.
4. A bundle (a folder) downloads as an uncompressed tar stream. Its digest is the manifest hash of the specification.

The receiving host writes `<rel_path>.deckcast-part`, checks the hash, renames the file and adds a `present` replica on its cache storage (section 7.2 of the specification).

### 4.4 Uploads

Uploads use the tus 1.0 resumable upload protocol, so that a large video file can continue after a network failure:

1. `POST /uploads` with `Upload-Length` and `Upload-Metadata` (file name, asset kind, title, optional asset ID and role, optional channel, optional BLAKE3 hash). The answer has the upload URL.
2. `PATCH /uploads/{id}` with `Upload-Offset` sends the next part. `HEAD /uploads/{id}` gives the offset after a failure.
3. Keep writes the parts to `<ingest root>/.deckcast-uploads/<upload uuid>.part`.
4. At the end, Keep computes the hash. When the client sent a hash and it is different, the upload fails. Otherwise Keep moves the file to its path on the ingest storage, adds the asset (or the file of an existing asset) and the replica, and starts the cataloguing jobs of the file.

The path on the ingest storage is `<channel prefix><yyyy>/<mm>/<asset uuid>/<file name>`. The channel prefix comes from the volume of the ingest storage (section 18.2 of the specification): the prefix of the channel of the upload, or the shared prefix when the upload has no channel. A storage that is not in a volume has no prefix, so that two uploads with the same name do not collide. A later job can move the file to the library storage.

An upload that has no new part for 24 hours expires and its part file is removed.

### 4.5 Changes

| Method and path | Effect |
| --- | --- |
| `POST /storages`, `PUT /storages/{id}`, `DELETE /storages/{id}` | Add, change and remove storages. |
| `PUT /hosts/{id}/mounts/{storage}` | Set the mount of a host. |
| `POST /storages/{id}/prepare` | Writes the marker on the Keep host (`prepare_root()`). |
| `POST /volumes`, `PUT /volumes/{id}`, `DELETE /volumes/{id}` | Add, change and remove volumes, their members and their channel prefixes. |
| `PUT /assets/{id}`, `DELETE /assets/{id}` | Change or remove an asset. Remove marks it `deleted`. A clean-up job removes the files later. |
| `POST /jobs` | Start a job (section 5). |

## 5 Cataloguing jobs

Keep runs jobs in a pool of worker threads. A job is a row in the table `keep_job` (module `keep` of the shared database), with a kind, a state (`queued`, `running`, `done`, `failed`, `cancelled`), progress, a result text and the host that runs it. A worker takes a job with a compare-and-set update (`UPDATE ... WHERE job_state = queued`), so that two Keep servers do not run the same job. This works the same on all five database back ends, which a row lock does not. At the start, `keepd` sets the jobs that were running on its host to `failed`.

| Job | Effect |
| --- | --- |
| `check-mounts` | `check_mounts()` for the Keep host. Runs each 60 s. |
| `scan` | Scan and reconcile one storage (section 8 of the specification). Runs on a schedule for each storage, and after an upload. |
| `hash` | Compute the BLAKE3 hash of files that have none, and verify replicas that were not verified for 30 days (the age is a setting). |
| `copy-plan` | For one engine: the files of its rundown window that its cache does not have. The station server sends the file list. Keep pins and copies. |
| `copy` | One copy between two storages that the Keep host mounts, or a download job of an engine. |
| `evict` | Apply the cache policy of a cache storage (section 7.4 of the specification). |
| `convert` | Make `house` and `proxy` files with `dc_media` (phase K4). |
| `volume-sync` | `plan_volume_sync()` for one volume, then the copies. Runs after an upload, after a scan of a member, and each night. |
| `cleanup` | Remove the files of `deleted` assets after a delay (7 days by default), and expired uploads. Abort multipart uploads to object storage that are older than 24 hours. |
| `backup` | Run one backup plan: the database archive, the asset copies and the settings files (section 17 of the specification). The scheduler adds this job at the `next_run_ms` of each enabled plan. |
| `backup-verify` | Read a sample of the backup replicas of a plan and compare their hashes. Each week. |
| `restore-test` | Import the newest database archive of a plan into a temporary SQLite database and compare the row counts with the manifest. Each month, when the plan asks for it. |

Jobs write their progress to the job row each second at most, and record changes of the entity `job` in the change log, so that the client shows the progress.

### 5.1 Backup API

| Method and path | Role | Result |
| --- | --- | --- |
| `GET /backup-plans`, `GET /backup-plans/{id}` | admin | The plans, with the last run and the next run time. |
| `POST /backup-plans`, `PUT /backup-plans/{id}`, `DELETE /backup-plans/{id}` | admin | Add, change or remove a plan. The server checks the cron expression and the time zone. |
| `POST /backup-plans/{id}/run` | admin | Start a run now. |
| `GET /backup-plans/{id}/runs` | admin | The runs, newest first, with their state, sizes and messages. |
| `GET /backup-plans/{id}/archives` | admin | The database archives on the target, with their time, size and manifest. |

`keepctl backup-plans`, `keepctl backup-run <plan>` and `keepctl restore-db <archive> --to <profile>` use this API. A restore runs on the computer of `keepctl`, not in `keepd`, because it writes to a new, empty database.

## 6 Management client

The desktop client `keep` uses `dc_ui` and the HTTPS API only. It has these views:

| View | Contents |
| --- | --- |
| Assets | A table with search and filters (kind, state, volume, channel, "no copy on host X"). Each row shows the number of present copies. A detail pane shows the files and the replicas of each file, their states and when they were verified, and the path that each host gets from resolve. |
| Volumes | The volumes (section 18 of the specification) and, below them, the engine caches. For the selected volume: its members with their location, priority, size used and copy count; the prefix of each channel; and the mount state of each member on each host. A member that is offline on one host shows as a notice with the member that the host reads in its place. |
| Uploads | Drop files on any view to upload them. Before an upload starts, the person sets the title, the kind, the channel, and a new or existing asset with a role. A progress bar for each file, with the paused, failed and finished uploads. |
| Jobs | Running and recent jobs, with progress and the result. Buttons to start a scan, a hash check or a clean-up. |
| Backups | The backup plans, their schedule, target, last run, next run and archives. A button to run a plan now. A warning when the last run of a plan failed or is older than two schedule intervals. |

The look:

1. The client uses the `dc_ui` theme in dark and light mode. Admin tools of the suite, Keep first, use the red accent of the theme (`#FF3B5C` in dark mode, `#D11F45` in light mode) by default. A setting can change the accent.
2. Red also shows errors (failed, offline, corrupt). Thus progress bars and size bars use a neutral color, and each state has a text label, not only a color.
3. A sidebar on the left gives the views, with a badge for the problems of each view: Assets, Volumes, Jobs, Uploads and Backups.

The [UI workshop canvas](https://claude.ai/artifact/Stw3eUfntNwU8RZ38PkL58) has the mockups of all views in both modes.

`keepctl` gives the same operations as text commands, for example `keepctl storages`, `keepctl scan <storage>`, `keepctl upload <file>` and `keepctl resolve <host id> <file id>`.

## 7 Performance

Keep follows the performance policy of the project: the hot paths have Google Benchmark benchmarks, and CI compares them with main.

| Path | Benchmark | Target |
| --- | --- | --- |
| Asset query with search and a page of 100 | `keep_server_bench` | < 5 ms with 100,000 assets on SQLite |
| `POST /resolve` of 500 files | `keep_server_bench` | < 5 ms |
| Download throughput | `keep_server_bench` | the disk or network speed, with a constant memory use (no whole-file buffers) |
| BLAKE3 hash | `keep_server_bench` | > 1 GB/s on one core with SIMD |
| Scan compare of 100,000 files | `keep_server_bench` | < 10 s on a local SSD without hashes |

## 8 Repository layout

```
keep/
  external/core/        core as a git submodule
  libs/keep_api/        API types, JSON forms, HTTP client
  libs/keep_server/     request handlers, jobs, uploads (keepd uses it; tests use it)
  server/               keepd: main, service integration, settings
  client/               keep: the dc_ui window
  cli/                  keepctl
  docs/                 this document and the reference documents
  packaging/            Dockerfile, systemd unit, Windows service files
```

## 9 Phases

| Phase | Contents | Needs |
| --- | --- | --- |
| K1 | Project set-up (submodule, presets, CI with caches and benchmarks), `keepd` with authentication, the query API, `POST /resolve`, downloads with ranges, `check-mounts`, `keepctl` for queries | core phase A1 |
| K2 | Uploads (tus), the `scan` and `hash` jobs, the job table. Done, except `POST /session`, which moves to K4 with the desktop client. | core phase A2 (scan, BLAKE3) |
| K3 | Copy plans, copies, downloads to engine caches, eviction, clean-up | core phase A3 |
| K4 | The desktop client, `convert` jobs for house and proxy files, the container image | `dc_ui` widgets, `dc_media` video encode |
| K5 | Object storages: add and check S3 storages, scan them, copy to and from them, downloads through Keep or with presigned URLs | core phase A5 (`dc_object`) |
| K6 | Backups: plans, the scheduler, the `backup`, `backup-verify` and `restore-test` jobs, encryption, retention, the backup API, `keepctl restore-db` | core phase A6, K5 |
| K7 | Volumes: the volume API and view, channel prefixes for uploads, the `volume-sync` job | core phase A7, K3 (K5 for S3 members) |

## 10 Open points

1. The HTTP library: decided. Keep uses the connection kit of core: `dc_server` for the web server, the routes, the roles and the tokens, and `dc_client` for the requests of `keepctl`. `dc_server` uses Drogon (MIT), and `dc_client` uses libcurl. The routes in `libs/keep_server` do not use Drogon, so the tests and the benchmarks run without a network.
2. Users: Keep has its own users in K1. When the station server has users and OpenID Connect, Keep uses the same accounts.
3. Backups and the station server: Keep runs the backup jobs. The station plan decides if the station server also starts them and how it shows the alerts.
4. A web client: the station plan has a web front end. It can use the Keep API for its library views, so that Keep needs no web client of its own.
