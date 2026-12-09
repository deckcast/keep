# DeckCast Keep

DeckCast Keep is the asset server of the DeckCast suite, with its management client. It keeps track of audio, video and other asset files on many storages (NAS shares, disks of playout servers and engine caches), sends files to playout engines that cannot reach a storage, receives uploads, and catalogues the storages: it finds new, moved and missing files and checks each copy with a hash. It runs headless on Linux, Windows and macOS, and it uses the shared DeckCast core libraries.

Keep is free software under the GNU GPL, version 3 or later.

For the details, read [docs/](docs/README.md).
