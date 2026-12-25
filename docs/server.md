# keepd: installation and settings

`keepd` is the Keep server. This document tells how to configure and start it. The API is in [api.md](api.md).

## 1 Build

1. Get the submodule: `git submodule update --init --recursive`.
2. Configure with a preset. With vcpkg: `cmake --preset linux-gcc`. Without vcpkg, install Drogon and libcurl (`libdrogon-dev` and `libcurl4-openssl-dev` on Debian and Ubuntu) and use `cmake --preset dev`.
3. Build: `cmake --build --preset linux-gcc`.

The build makes `server/keepd` and `cli/keepctl`. Set `KEEP_BUILD_SERVER=OFF` to build only the libraries and their tests, without Drogon.

The Drogon package of Debian and Ubuntu has no TLS. Use vcpkg for a `keepd` with TLS.

## 2 Settings

`keepd --config FILE` reads the settings from `FILE`. Without `--config`, `keepd` reads `keepd.json` in the system settings folder of DeckCast, if the file exists. Otherwise it uses the defaults.

```json
{
  "listen": "0.0.0.0",
  "port": 8640,
  "tls": {"cert": "/etc/deckcast/keep.crt", "key": "/etc/deckcast/keep.key"},
  "database": "/etc/deckcast/database.json",
  "workers": 8,
  "io_threads": 0,
  "host_name": "NAS 1",
  "check_mounts_seconds": 60,
  "max_body_bytes": 1048576
}
```

| Key | Default | Meaning |
| --- | --- | --- |
| `listen` | `127.0.0.1` | The address to listen on. |
| `port` | `8640` | The TCP port. |
| `tls` | none | The certificate and the private key, as PEM files. Without `tls`, `keepd` uses plain HTTP. |
| `allow_plain_http` | `false` | Permits plain HTTP on an address that is not loopback. Use it only when a TLS proxy is in front of `keepd`. |
| `database` | none | The database profile file of core (`dc_db`). Without it, `keepd` uses the default profile search of core. |
| `workers` | `8` | The number of database connections and worker threads. |
| `io_threads` | `0` | The number of HTTP threads. `0` gives one thread for each CPU. |
| `max_waiting` | `1024` | The most requests that wait for a worker. More requests get the status 503. |
| `host_name` | the computer name | The name of the Keep host in the database. |
| `check_mounts_seconds` | `60` | The time between two mount checks: 5 to 86400. |
| `max_body_bytes` | `1048576` | The largest JSON request body. |
| `job_threads` | `2` | The number of job worker threads: 1 to 64. |
| `scan_every_minutes` | `60` | The time between two scheduled `scan` jobs of a storage. `0` stops the schedule. |
| `hash_every_hours` | `24` | The time between two scheduled `hash` jobs of a storage. `0` stops the schedule. |
| `verify_age_days` | `30` | A `hash` job checks the replicas that were not verified for this time. |
| `upload_max_bytes` | `0` | The largest upload. `0` gives no limit. |
| `upload_chunk_bytes` | `67108864` | The largest part of an upload: 64 KiB to 4 GiB. When `max_body_bytes` is larger, it is the limit. |
| `upload_expire_hours` | `24` | An upload with no new part for this time expires: 1 to 8760. |

An unknown key is an error, so that `keepd` does not ignore a spelling mistake.

**Warning:** Without TLS, tokens cross the network as plain text. `keepd` does not start with plain HTTP on an address that is not loopback, unless `allow_plain_http` is `true`.

`keepd --version` writes the version, the source code URL, the licence and the third-party components. `keepd --licenses` writes the full licence text and the notice of each third-party component.

## 3 Host identity

`keepd` is a host in the asset database. It gets its UUID from `DECKCAST_HOST_ID`, or from `host.json` in the system settings folder, or from `host.json` in the user data folder. See the host identity in `docs/specs/asset-storage.md` of core. At each start, `keepd` adds its host, or updates the name of its host.

For a service that runs as a system account, write `host.json` in the system settings folder before the first start. Then the UUID does not change when the account changes.

## 4 Tokens

Make the first admin token on the Keep computer:

```sh
keepd --config /etc/deckcast/keepd.json --create-token "Admin" --role admin
```

`keepd` writes the token on the standard output and stops. The database keeps only the hash, so you cannot see the token again. Make a token for each engine with the `host` role and its host ID:

```sh
keepd --config /etc/deckcast/keepd.json --create-token "Engine 1" --role host --host 7
```

## 5 Start

```sh
keepd --config /etc/deckcast/keepd.json
```

At the start, `keepd`:

1. Reads and checks the settings.
2. Opens the database and installs or updates the schema of the modules `assets`, `server` and `keep`. The first start after an update moves the tokens of Keep to the table that all the DeckCast servers share. The tokens do not change.
3. Adds or updates its host.
4. Listens on the address and the port.
5. Checks its mounts, then checks them again each `check_mounts_seconds`.
6. Sets the jobs that were running on this host to `failed`, and starts the job threads.
7. Each minute, adds the scheduled `scan` and `hash` jobs, and ends the expired uploads.

The HTTP threads only read requests and send responses. The database operations run on the worker threads. Each worker uses its own database connection from a pool. When a request changes a storage or a mount, all connections read the mounts again before their next request.

## 6 Benchmarks

`keep_server_bench` measures the handlers without HTTP on a library of 2000 tracks: the token check, an asset page, `POST /resolve` of 1, 100 and 1000 files, the plan of a download, an upload part of 64 KiB and 1 MiB, and the life of one job (add, claim, progress, finish). CI runs it on each pull request and compares the result with `main`.
