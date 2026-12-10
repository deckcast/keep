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

The exit status is 0 when the server gives a 2xx status. It is 1 for other statuses and when the server cannot be reached, and 2 for a usage error.

`keepctl download` keeps the full response in memory. Use it for tests and small files. Phase K2 adds streamed downloads.
