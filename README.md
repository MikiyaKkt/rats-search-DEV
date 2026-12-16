# Rats Search Adv

**English** · [简体中文](README.zh-CN.md)

Rats Search Adv is a fork of **Rats Search**, a BitTorrent search engine with a built-in torrent client. It retains DHT-based indexing, Manticore full-text search, peer-to-peer search, and the Qt desktop and headless modes.

The original repository was [DEgITx/rats-search](https://github.com/DEgITx/rats-search). The upstream project now lives at [librats/rats-search](https://github.com/librats/rats-search). This fork is maintained at [MikiyaKkt/rats-search-DEV](https://github.com/MikiyaKkt/rats-search-DEV) and uses its own [version](VERSION), [changelog](CHANGELOG.md), and [release channel](https://github.com/MikiyaKkt/rats-search-DEV/releases).

## What this fork adds

| Area | Rats Search Adv changes |
| --- | --- |
| Search | Better matching for Chinese and other scripts with continuous text, plus exact phrases in quotes, space-separated terms, and optional typo matching. File search requires all terms to match the same path. [Search guide](docs/MANUAL.md#searching-torrents-and-files) |
| Search responsiveness | Desktop, API, and peer searches run in the background. The desktop accepts remote replies for the active request only and queries peers that support request IDs. It can still answer compatible searches from older clients. [Search notes](docs/SEARCH_EXECUTION_PLAN.md) |
| Torrent library | Version 1.3.0 adds batch import from `.torrent` files, folders and magnet links. Browse the local index, inspect files, and exclude or restore individual torrents and selections. [Library guide](docs/MANUAL.md#importing-torrents) |
| Content modes | Version 1.3.0 starts with adult content hidden in desktop search and the library. Five clicks on the icon at the left of the search bar within three seconds reveal the mode selector. [Content modes](docs/MANUAL.md#adult-content-modes) |
| Favorites | Add multiple results at once, organize favorites in folders, and hide favorited torrents in search. Export selected items, a folder, or the entire collection as JSON or Excel, with optional file lists and favorite dates. [Favorites guide](docs/MANUAL.md#organizing-and-exporting-favorites) |
| Data relocation | Move the database, favorites, and settings from Storage settings or at the next startup. The app pauses its services and opens the copied database before switching. The original directory remains as a backup. [Data migration guide](docs/MANUAL.md#moving-the-data-directory) |
| Download controls | Select files, manage queue and bandwidth limits, set weekly bandwidth schedules, and configure seeding goals. [Download guide](docs/MANUAL.md#s3-advanced-controls) |
| Indexer performance | Tune parallel metadata requests, the pending task limit, and database batch size. [Crawler guide](docs/MANUAL.md#crawler-concurrency) |

## Download and run

Get [Rats Search Adv v1.3.0](https://github.com/MikiyaKkt/rats-search-DEV/releases/tag/v1.3.0-adv.1) from this fork's release page.

| Platform | v1.3.0 package |
| --- | --- |
| Windows x64 | Installer `*-setup.exe` or portable `.zip`. Extract the ZIP and run `RatsSearch.exe`. |
| Linux x64 | `.AppImage` |
| macOS Apple Silicon | `.dmg` |

The app's display name is **Rats Search Adv**. The executable is still named `RatsSearch` (`RatsSearch.exe` on Windows), and upgrading from this fork's v1.1.0 retains its default data directory and settings. The first start with an older index may rebuild it. [Search index migration](docs/MANUAL.md#searching-torrents-and-files)

Search for `电影` to match a continuous Chinese term, `电影 1080p` to require both terms, or `"Ubuntu Linux"` for an exact phrase. Enable **Fuzzy** to include matches with a one-character correction.

To run without a GUI, add `--console`. Add `--data-dir <path> --no-remember-data-dir` to use a separate profile without changing the remembered directory. [Server guide](docs/SERVER.md) · [REST and WebSocket API](docs/API.md)

## Build from source

Use a C++17 compiler, CMake 3.16 or newer, Qt 6 with WebSockets and LinguistTools, and Ninja for the commands below. The release workflow uses Qt 6.10.1. On Windows, run `build-windows.cmd -Release` from the desired source checkout to build, test, and package a versioned portable ZIP. [Windows build guide](docs/BUILD_WINDOWS.md)

The commands below check out the v1.3.0 source and its pinned submodules.

```bash
git clone --branch v1.3.0-adv.1 --recurse-submodules https://github.com/MikiyaKkt/rats-search-DEV.git
cd rats-search-DEV
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DRATS_SEARCH_BUILD_TESTS=ON
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The executable or macOS app bundle is under `build/bin/`. The build uses the bundled librats submodule by default. [Submodule sources](.gitmodules)

## Issues and license

Report issues with Rats Search Adv in [this fork's issue tracker](https://github.com/MikiyaKkt/rats-search-DEV/issues). For the original project, use the [upstream repository](https://github.com/librats/rats-search).

Thanks to Alexey Kasyanchuk (DEgITx) and the upstream contributors. The project is distributed under the [MIT License](LICENSE).
