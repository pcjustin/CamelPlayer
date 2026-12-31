# CamelPlayer third-party notices

CamelPlayer is licensed under the Mozilla Public License 2.0 ([LICENSE](LICENSE)); versions published before the change remain under GPLv3. Each dependency keeps its own license. This guide does not replace the complete upstream terms preserved under [third_party/licenses](third_party/licenses), and [third_party/dependencies.json](third_party/dependencies.json) records every dependency's exact version, license and source.

## CamelPlayer's own files

Every CamelPlayer file that can hold a comment starts with the MPL-2.0 header. Files that cannot (JSON, images, lockfiles) are covered by LICENSE. The logo files `assets/CamelPlayer.ico` and `assets/camelplayer-logo.jpg` are Justin Lu's own work, licensed under MPL-2.0 like the code. The recordings used for local testing are third-party material; they stay outside the repository and are never part of a release.

`msbuild/check-licenses.ps1`, run by `build.ps1` and the packaging script, fails when a file lacks the header, a dependency in vcpkg, Cargo.lock or packages.config is missing from the inventory, its license text or this guide, or a test recording is tracked.

## What a release contains

- `CamelPlayer-<version>-win-x64.zip`: the program, `LICENSE.txt` (MPL-2.0), this guide, `dependencies.json` and the complete `licenses` folder.
- `CamelPlayer-<version>-win-x64-third-party-source.zip`: the exact upstream source archives and vcpkg port trees (with their patches) of the LGPL and MPL libraries linked into the program. See [Source access and relinking](#source-access-and-relinking).
- `CamelPlayer-<version>-macos-arm64.dmg`: the Mac app, with the same files in its `Contents/Resources`. Its libraries are built from the same versions, sources and patches, so the third-party source zip is the Mac's as well.
- CamelPlayer's own source is the repository at the release tag; GitHub's archive of the tag supplies it.

## Native libraries

Built through vcpkg (`vcpkg.json`, triplet `x64-windows-static-md`). "Linked" libraries are part of CamelPlayer.exe or ship beside it; test-only libraries are linked into the test program and never ship; build-only ones are used while building another library.

| Component | Package | Version | License | Use | Text |
|---|---|---|---|---|---|
| libsndfile | `libsndfile` | 1.2.2#2 | LGPL-2.1-or-later | tests only | [Notice](third_party/licenses/native/libsndfile.txt) |
| libFLAC | `libflac` | 1.5.0 | BSD-3-Clause | tests only | [Notice](third_party/licenses/native/libflac.txt) |
| libogg | `libogg` | 1.3.6#1 | BSD-3-Clause | tests only | [Notice](third_party/licenses/native/libogg.txt) |
| libvorbis | `libvorbis` | 1.3.7#4 | BSD-3-Clause | tests only | [Notice](third_party/licenses/native/libvorbis.txt) |
| Opus | `opus` | 1.6.1 | BSD-3-Clause | tests only | [Notice](third_party/licenses/native/opus.txt) |
| zlib | `zlib` | 1.3.2#2 | Zlib | linked | [Notice](third_party/licenses/native/zlib.txt) |
| WIL | `wil` | 1.0.260126.7 | MIT | linked | [Notice](third_party/licenses/native/wil.txt) |
| nlohmann-json | `nlohmann-json` | 3.12.0#2 | MIT | linked | [Notice](third_party/licenses/native/nlohmann-json.txt) |
| GoogleTest | `gtest` | 1.18.0 | BSD-3-Clause | tests only | [Notice](third_party/licenses/native/gtest.txt) |
| LAME | `mp3lame` | 3.100#17 | LGPL-2.0-only | tests only | [Notice](third_party/licenses/native/mp3lame.txt) |
| libsoxr | `soxr` | 0.1.3#9 | LGPL-2.1-or-later | linked | [Notice](third_party/licenses/native/soxr.txt) |
| libebur128 | `libebur128` | 1.2.6#3 | MIT | linked | [Notice](third_party/licenses/native/libebur128.txt) |
| SQLite (with FTS5) | `sqlite3` | 3.53.4#2 | Public domain (SQLite blessing) | linked | [Notice](third_party/licenses/native/sqlite3.txt) |
| TagLib | `taglib` | 2.3.1 | LGPL-2.1-only OR MPL-1.1 | linked | [Notice](third_party/licenses/native/taglib.txt) |
| UTF8-CPP | `utfcpp` | 4.2.1 | BSL-1.0 | linked | [Notice](third_party/licenses/native/utfcpp.txt) |
| libwebp | `libwebp` | 1.6.0#3 | BSD-3-Clause | linked | [Notice](third_party/licenses/native/libwebp.txt) |
| OpenCC | `opencc` | 1.4.1 | Apache-2.0 | linked | [Notice](third_party/licenses/native/opencc.txt) |
| ICU (collation, with the Chinese data alone) | `icu` | 78.3#2 | Unicode-3.0 | linked | [Notice](third_party/licenses/native/icu.txt) |
| marisa-trie | `marisa-trie` | 0.3.1 | BSD-2-Clause | linked | [Notice](third_party/licenses/native/marisa-trie.txt) |
| darts-clone | `darts-clone` | 1767ab87cffe#4 | BSD-2-Clause | linked | [Notice](third_party/licenses/native/darts-clone.txt) |
| RapidJSON | `rapidjson` | 2025-02-26#1 | MIT | linked | [Notice](third_party/licenses/native/rapidjson.txt) |
| TCLAP | `tclap` | 1.2.5 | MIT | build only | [Notice](third_party/licenses/native/tclap.txt) |

## Adapted code

The headphone crossfeed (`rust/audio_engine/src/crossfeed.rs`) follows the filters of libbs2b by Boris Mikhaylov, used under the MIT license ([notice](third_party/licenses/adapted/libbs2b.txt)). No libbs2b code is linked.

The ALAC decoder (`rust/camel_codecs/src/alac.rs`) is written after Apple's [reference decoder](https://github.com/macosforge/alac), copyright Apple Inc., used under the Apache License 2.0 ([notice](third_party/licenses/adapted/alac.txt)).

The AAC decoder (`rust/camel_codecs/src/aac`) is written after [libxaac](https://github.com/ittiam-systems/libxaac) 0.1.14, copyright The Android Open Source Project, originally by Ittiam Systems, used under the Apache License 2.0 ([notice](third_party/licenses/adapted/libxaac.txt)). No libxaac code is linked.

The APE decoder (`rust/camel_codecs/src/ape.rs` and `rust/camel_codecs/src/ape`) is written after the [Monkey's Audio](https://monkeysaudio.com) SDK 13.74, copyright Matthew T. Ashland, used under the 3-clause BSD license ([notice](third_party/licenses/adapted/monkeys-audio.txt)). No SDK code is linked.

The Mac build reads WinUI's colors, corner radii and type ramp from three files of [microsoft-ui-xaml](https://github.com/microsoft/microsoft-ui-xaml), commit `19dcc58`, kept unchanged in `third_party/winui`, and shows the [Fluent UI System Icons](https://github.com/microsoft/fluentui-system-icons) fonts, commit `acc9fda`, kept unchanged in `third_party/fluent-icons`. Both are copyright Microsoft Corporation, used under the MIT license ([WinUI notice](third_party/licenses/adapted/winui.txt), [icons notice](third_party/licenses/adapted/fluentui-system-icons.txt)). The Windows build uses neither.

DTS is a trademark of its owner. CamelPlayer names the format only to describe it, and is neither licensed nor endorsed by that owner. Two codebooks of the DTS core decoder (the VQ tables in `rust/camel_codecs/src/dts/tables.rs`), as data, and the test files `dts-51-lfe` and `dts-stereo` in `tests/fixtures` come from oxideav-dts 0.0.2, commit `ec55712`, copyright Karpelès Lab Inc., used under the MIT license ([notice](third_party/licenses/adapted/oxideav-dts.txt)).

## Rust components

The Rust Engine and decoders use no crates but CamelPlayer's own; the standard library is linked into CamelPlayer.exe with them.

| Component | Version | License | Text |
|---|---|---|---|
| `Rust standard library` | 1.101.0 | MIT OR Apache-2.0 | [Notices](third_party/licenses/rust-runtime/) |

## Microsoft components

NuGet packages from `src/ControlPoint/packages.config`, and the Visual C++ runtime DLLs the release ships beside the program. The Windows App SDK and WinUI binaries use Microsoft Software License Terms, independently of the MIT license on their public repository source. CppWinRT is MIT. The WebView2 SDK wrapper uses BSD-3-Clause with additional NOTICE material; this is not the separate browser runtime's license. The Windows SDK build tools carry no terms in their package, so the installed Windows SDK's license and third-party notices of the same release are kept. Microsoft-provided notices include Newtonsoft.Json, Antlr3.Runtime and StringTemplate4. The Visual C++ runtime folder also records the official source of its redistribution terms.

| Package | Version | Use | Text |
|---|---|---|---|
| `Microsoft.Web.WebView2` | 1.0.3179.45 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.Web.WebView2.1.0.3179.45/) |
| `Microsoft.Windows.CppWinRT` | 2.0.250303.1 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.Windows.CppWinRT.2.0.250303.1/) |
| `Microsoft.Windows.SDK.BuildTools` | 10.0.26100.4654 | build | [Notices](third_party/licenses/microsoft/Microsoft.Windows.SDK.BuildTools.10.0.26100.4654/) |
| `Microsoft.Windows.SDK.BuildTools.MSIX` | 1.7.20250829.1 | build | [Notices](third_party/licenses/microsoft/Microsoft.Windows.SDK.BuildTools.MSIX.1.7.20250829.1/) |
| `Microsoft.WindowsAppSDK.Base` | 1.8.251216001 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.WindowsAppSDK.Base.1.8.251216001/) |
| `Microsoft.WindowsAppSDK.DWrite` | 1.8.25122902 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.WindowsAppSDK.DWrite.1.8.25122902/) |
| `Microsoft.WindowsAppSDK.Foundation` | 1.8.260803002 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.WindowsAppSDK.Foundation.1.8.260803002/) |
| `Microsoft.WindowsAppSDK.InteractiveExperiences` | 1.8.260708001 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.WindowsAppSDK.InteractiveExperiences.1.8.260708001/) |
| `Microsoft.WindowsAppSDK.Runtime` | 1.8.260921001 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.WindowsAppSDK.Runtime.1.8.260921001/) |
| `Microsoft.WindowsAppSDK.WinUI` | 1.8.260803003 | headers or runtime | [Notices](third_party/licenses/microsoft/Microsoft.WindowsAppSDK.WinUI.1.8.260803003/) |
| `Microsoft.VCRedist (msvcp140, vcruntime140, vcruntime140_1)` | 14.51.36247.0 | runtime | [Notices](third_party/licenses/microsoft/MSVC-2026/) |

## Build tools

vcpkg host ports used while building the native libraries above. None is linked into CamelPlayer or included in a release. Visual Studio, CMake, NASM, Python, PowerShell and the MSYS2 tools that vcpkg downloads for its own use are part of the development environment and are not distributed either.

| vcpkg host port | Version | License | Text |
|---|---|---|---|
| `icu` (its data tools) | 78.3#2 | Unicode-3.0 | [Notices](third_party/licenses/build-tools/icu/) |
| `pkgconf` | 3.0.3#1 | ISC AND BSD-2-Clause AND BSD-4-Clause (getopt) AND GPL-2.0-or-later WITH Autoconf-exception-generic (pkg.m4) | [Notices](third_party/licenses/build-tools/pkgconf/) |
| `vcpkg-cmake` | 2025-08-07 | MIT | [Notices](third_party/licenses/build-tools/vcpkg-cmake/) |
| `vcpkg-cmake-config` | 2026-07-21 | MIT | [Notices](third_party/licenses/build-tools/vcpkg-cmake-config/) |
| `vcpkg-cmake-get-vars` | 2025-05-29 | MIT | [Notices](third_party/licenses/build-tools/vcpkg-cmake-get-vars/) |
| `vcpkg-make` | 2026-07-09#1 | MIT | [Notices](third_party/licenses/build-tools/vcpkg-make/) |
| `vcpkg-msbuild` | 2023-08-08 | MIT | [Notices](third_party/licenses/build-tools/vcpkg-msbuild/) |
| `vcpkg-pkgconfig-get-modules` | 2024-04-03 | MIT | [Notices](third_party/licenses/build-tools/vcpkg-pkgconfig-get-modules/) |
| `vcpkg-tool-meson` | 1.9.0#10 | MIT (port scripts) AND Apache-2.0 (Meson) | [Notices](third_party/licenses/build-tools/vcpkg-tool-meson/) |

## Online services

Artist pictures are looked up online only while the user allows it (asked on the first artist page; Settings › Connections › **Look up artist pictures on Wikimedia Commons**). CamelPlayer then sends an artist's or composer's name to [MusicBrainz](https://musicbrainz.org), the artist's Wikidata item to [Wikidata](https://www.wikidata.org) and the picture's file name to [Wikimedia Commons](https://commons.wikimedia.org), identifying itself as `CamelPlayer/<version> (https://github.com/pcjustin/CamelPlayer)` and asking MusicBrainz at most once a second. MusicBrainz and Wikidata publish their data under CC0. A Commons picture keeps its own free license (public domain, CC0, CC BY or CC BY-SA): the artist page names its author and license and links to the file's page, which holds the full terms. Pictures are kept in the user's library database and are never part of a release. No account or key is involved.

Discord Rich Presence is off until the user switches it on (Settings › Connections). CamelPlayer then sends the playing track's title, artists, album, timing and signal path state to the Discord desktop app on the same computer through its local pipe; Discord shows them on the user's profile under its own terms. With **Show the cover on Discord too** on, CamelPlayer downloads [cloudflared](https://github.com/cloudflare/cloudflared) (Apache-2.0), a pinned release whose SHA-256 is compiled in, from Cloudflare's GitHub releases into its data folder the first time, and runs it while music plays to open an anonymous [Cloudflare quick tunnel](https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/do-more-with-tunnels/trycloudflare/) to a local server that serves only the playing track's cover, a 512 px JPEG without metadata, at a random path. cloudflared is not part of a release. No account or key is involved.

Sending listens to [ListenBrainz](https://listenbrainz.org) is off until the user switches it on and enters the user token of their own account (Settings › Connections). CamelPlayer then sends the title, artists, album, length and time of the library tracks played to ListenBrainz over HTTPS, identifying itself as `CamelPlayer/<version> (https://github.com/pcjustin/CamelPlayer)`, at most once a second. ListenBrainz, run by the MetaBrainz Foundation, shows them publicly on the user's page under its own terms.

## Source access and relinking

The LGPL libraries (libsoxr, TagLib) are linked statically into CamelPlayer.exe. Because CamelPlayer's complete source and build scripts are public, anyone can rebuild CamelPlayer against a modified version of any of them:

1. Get CamelPlayer's source at the release tag and `CamelPlayer-<version>-win-x64-third-party-source.zip` from the same release.
2. Install Visual Studio 2026 with the C++ desktop workload and the Rust toolchain recorded in `third_party/licenses/rust-runtime/toolchain.txt`.
3. Copy the library's `native/<name>/port` folder from the source zip into `third_party/vcpkg-ports/<name>`, which `vcpkg.json` already uses for overlay ports, and change its `portfile.cmake` to build your modified source (for example, point `SOURCE_PATH` at a local folder instead of the upstream download).
4. Run `.\build.ps1 -Configuration Release`. The new CamelPlayer.exe and package contain your version of the library.

The vcpkg port trees are also identified by the `port_source` tree hashes in the inventory, and the upstream archives by their SHA-512 checksums.

## Distribution status

CamelPlayer contains no Steinberg ASIO SDK code. Its ASIO host (`src/OutputBridge/AsioAbi.h`, `AsioOutput.cpp`) is an independent implementation of the driver interface, written from the interface's layout and values for interoperability. ASIO is a trademark of Steinberg Media Technologies GmbH; CamelPlayer is not affiliated with or endorsed by Steinberg.

MPL-2.0 permits combining CamelPlayer code with Microsoft-licensed WinUI/Windows App SDK binaries; those binaries stay under Microsoft's terms, which ship with the package. Binary releases provide the CamelPlayer source as MPL-2.0 requires (Source Code Form of covered files) and keep the LGPL and MPL obligations of the dependencies as described above.
