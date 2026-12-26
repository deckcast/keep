# keepctl: the command-line client

`keepctl` sends requests to a `keepd` server and writes the JSON responses. The API is in [api.md](api.md).

## 1 Server and token

```sh
export KEEP_URL=https://keep.example.net:8640
export KEEP_TOKEN=keep_...
```

The options `--server URL` and `--token TOKEN` replace these variables. Without a server, `keepctl` uses `http://localhost:8640`.

## 2 Commands

| Command | Result |
| --- | --- |
| `keepctl --version` | The version, the source code URL, the licence and the third-party components. |
| `keepctl --licenses` | The full licence text and the notice of each third-party component. |
| `keepctl status` | The API version and the host of the server. |
| `keepctl assets [TEXT] [--after ID]` | Up to 100 assets whose title contains the text. |
| `keepctl asset ID` | One asset with its files and replicas. |
| `keepctl file ID` | One file with its replicas. |
| `keepctl storages` | All storages. |
| `keepctl storage ID` | One storage with its mounts. |
| `keepctl hosts` | All hosts. |
| `keepctl mounts HOST` | The mounts of a host. |
| `keepctl resolve HOST FILE...` | The path of each file on the host, or its sources. |
| `keepctl changes [AFTER]` | The asset changes after a change ID. |
| `keepctl download FILE OUT [--range FIRST-LAST]` | Writes the content of a file, or a part of it, to `OUT`. |
| `keepctl check-mounts` | Checks the mounts of the server now. Needs an admin token. |
| `keepctl jobs [--state S] [--kind K] [--storage ID] [--before ID]` | Up to 100 jobs, newest first. |
| `keepctl job ID` | One job with its progress and result. |
| `keepctl scan STORAGE [--hash] [--register]` | Adds a scan job for a storage. Needs an admin token. |
| `keepctl hash STORAGE [--all]` | Adds a hash check job for a storage. Needs an admin token. |
| `keepctl cancel ID` | Cancels a job. Needs an admin token. |
| `keepctl uploads [--all]` | Your uploads. `--all` gives the uploads of all tokens (admin). |
| `keepctl upload FILE [OPTIONS]` | Sends a file in parts and writes the upload when it is finished. |
| `keepctl cancel-upload UPLOAD` | Stops an upload and removes its part file. |

The exit status is 0 when the server gives a 2xx status. It is 1 for other statuses and when the server cannot be reached, and 2 for a usage error.

`keepctl download` writes each block of a whole file to the disk when it arrives. The data goes to `OUT.part`, which becomes `OUT` when all the data is there. A download with `--range` keeps the part in memory.

`keepctl` uses the proxy settings of the environment (`http_proxy`, `https_proxy`). Put the name of the server in `no_proxy` to connect without the proxy.

## 3 Uploads

`keepctl upload` sends a file with the tus protocol. The options are:

| Option | Meaning |
| --- | --- |
| `--title T`, `--kind K`, `--asset ID`, `--role R`, `--name N`, `--storage ID` | The metadata of the upload. See section 4.10 of [api.md](api.md). |
| `--hash blake3:HEX` | The hash of the file. The server rejects the file when its hash is different. |
| `--chunk BYTES` | The size of one part. Default: 8 MiB. It must not be more than `upload_chunk_bytes` of the server. |
| `--resume UPLOAD` | Continues an upload. `keepctl` asks the server for the offset, then sends the rest. |

When a part fails, `keepctl` writes the offset and the upload ID. Run the same command again with `--resume UPLOAD`.
