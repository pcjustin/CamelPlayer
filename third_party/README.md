# CamelPlayer third-party dependencies

This directory holds upstream source distributed directly with CamelPlayer and supplementary license notices. CamelPlayer-owned adapters and bridges remain with the application source. The CamelPlayer brand assets are kept separately in `assets/`. Package-manager downloads, caches, and build outputs are not committed.

| Component | Source management | CamelPlayer integration |
|---|---|---|
| libsoxr | `vcpkg.json` with a pinned baseline | Resampling in the Rust Engine through `rust/audio_engine/src/resample.rs`; linked by the C++ executables |
| SQLite (FTS5) | `vcpkg.json` with a pinned baseline | `library.db` in the Server through `src/Server/Library/Sqlite.cpp` |
| ICU (collation) | Overlay port `vcpkg-ports/icu`: vcpkg's own port of 78.3#2 (MIT, Copyright (c) Microsoft Corporation; its text is in `licenses/build-tools/vcpkg-cmake/copyright.txt`), changed only to keep the Chinese collation data alone (`trim-data.py`) and without a patch it does not apply | The library's sort keys in `src/Server/Library/LibraryText.cpp` |
| LAME | `vcpkg.json` (`mp3lame`) with a pinned baseline | MP3 test fixtures in `tests/LameFixture.cpp`; linked into tests.exe only |
| libsndfile | `vcpkg.json` with a pinned baseline | ADPCM test files in `src/Tools/testaudio/TestAudio.cpp`; linked into camelcli and the tests only |
| oxideav-dts | Two codebooks as data, from commit `ec55712` | `rust/camel_codecs/src/dts/tables.rs` |
| libFLAC | vcpkg `libflac` | Test-audio encoding and independent reference decoding in `src/Tools/testaudio/TestAudio.cpp`; linked into camelcli and the tests only |

The vcpkg installation is generated under `vcpkg_installed`; Cargo output is generated under `build/cargo`. Both are ignored by Git.

Keep upstream license files with vendored code. Collected notices for native, Rust and Microsoft dependencies are in `licenses`; exact versions and source locations are in `dependencies.json`. Refresh snapshots with `msbuild/collect-licenses.ps1` after restoring dependencies. See [the distribution guide](../THIRD-PARTY-NOTICES.md) for source-access obligations and the distribution status.
