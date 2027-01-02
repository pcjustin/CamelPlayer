# CamelPlayer

![CamelPlayer logo](assets/camelplayer-logo.jpg)

CamelPlayer is a music player for Windows and the Mac, for listening through a DAC. It plays FLAC, ALAC, APE, WAV, AIFF, DSD, AAC and MP3 bit-perfect over WASAPI exclusive, ASIO or Kernel Streaming on Windows and CoreAudio exclusive on the Mac, shows exactly what reaches the device, and keeps a large library on local drives or a NAS quick to browse. As in Roon, every output is a zone of its own, several playing at once, and CamelPlayer on other computers can control the one that plays.

It is built with C++20, WinUI 3, SwiftUI and Rust, and is a separate project from the earlier macOS CamelPlayer, a controller for streaming from MinimServer to a network player, with which it shares only its name.

**Download:** a portable zip for Windows or a dmg for the Mac from [GitHub Releases](https://github.com/pcjustin/CamelPlayer/releases), no installer needed. **Read:** the [user guide](guide/UserGuide.md) ([繁體中文](guide/UserGuide.zh-TW.md)), also inside the zip, and [what changed](CHANGELOG.md).

## Support

If you enjoy CamelPlayer, [buy me a bubble tea](https://juscla.bobaboba.me) to support its development.

## Screenshots

The screenshots show a demo library with made-up albums, covers and lyrics, and outputs given made-up names.

On Windows:

| ![Home](assets/screenshots/home.png) | ![Album wall](assets/screenshots/albums.png) |
|:---:|:---:|
| Home: recently played and recently added albums, the playing track's waveform in the playback bar | The album wall with its jump bar |
| ![Album details](assets/screenshots/album.png) | ![Queue and signal path](assets/screenshots/playback.png) |
| Album details with format badges and favorites | The queue and the signal path of bit-perfect playback over WASAPI exclusive |
| ![Now Playing with lyrics](assets/screenshots/now-playing.png) | ![Now Playing on the artist's picture](assets/screenshots/now-playing-artist.png) |
| Now Playing: the cover beside the lyrics, a translation lit with its line | Now Playing without lyrics, over the artist's picture |
| ![Sleep timer](assets/screenshots/sleep-timer.png) | ![File details](assets/screenshots/file-details.png) |
| The sleep timer, its time left beside the playback bar | File details: every tag and the technical data |
| ![Library health](assets/screenshots/health.png) | ![Duplicate tracks](assets/screenshots/duplicates.png) |
| Library health: albums without a cover, tracks lacking tags | Duplicate tracks, with the one to keep |
| ![Finding damaged files](assets/screenshots/file-check.png) | |
| Settings: a check that reads every file to find damaged ones | |
| ![Output menu](assets/screenshots/output-menu.png) | ![Audio outputs](assets/screenshots/outputs.png) |
| The output menu: the computer's speakers playing, a DAC and network players to switch to | Settings: audio outputs with names of your choice |
| ![Output settings](assets/screenshots/output-settings.png) | ![Upsampling in the signal path](assets/screenshots/upsampling.png) |
| An output's own page in Settings: upsampling to the highest whole multiple of the file's rate | The signal path while upsampling 44.1 kHz to 176.4 kHz |
| ![Parametric EQ](assets/screenshots/dsp.png) | ![DSP menu](assets/screenshots/dsp-menu.png) |
| The parametric EQ of the output in use, shown as processed | The DSP menu of the output in use |
| ![Folder tree](assets/screenshots/folders.png) | ![Listening](assets/screenshots/listening.png) |
| The folder tree with the playing track marked | Listening: time and plays for a period, with its chart |
| ![Output status](assets/screenshots/settings.png) | ![Black theme](assets/screenshots/black.png) |
| Settings: the output status during playback | The black theme, for OLED screens |

On the Mac:

| ![Home on the Mac](assets/screenshots/mac-home.png) | ![Now Playing on the Mac](assets/screenshots/mac-now-playing.png) |
|:---:|:---:|
| Home: recently played and recently added albums | Now Playing: the cover beside the lyrics |
| ![Queue and signal path on the Mac](assets/screenshots/mac-queue.png) | ![Audio outputs on the Mac](assets/screenshots/mac-outputs.png) |
| The queue and the signal path in CoreAudio's shared mode, muted: every step that changes the samples is shown | Settings: the Mac's own outputs, network players and AirPlay, with names of your choice |

## Features

### Sound

- **Bit-perfect playback** of 16- and 24-bit lossless files through WASAPI exclusive, ASIO or Kernel Streaming on Windows and CoreAudio exclusive on the Mac, and a shared mode on both when other programs must play too.
- **DSD** from DSF and DSDIFF files as native DSD on ASIO, or as DoP over ASIO, Kernel Streaming and the exclusive modes, up to DSD512 where the device takes it.
- **Every conversion is shown.** When a device does not take a file as it is, CamelPlayer resamples, downmixes to stereo, dithers to a lower bit depth or decodes a DTS-CD file and marks the path as processed, or, if you choose, skips the file and tells you. DSD becomes PCM only when you allow it.
- **The signal path on screen:** badges show bit-perfect, processed, lossy source or raw DSD playback, and the lamp opens the signal path in a panel above the playback bar: the source, processing and output stages, one row per step with its format and a dot for its state.
- **DSP** in Settings › DSP: a parametric EQ (five bands to start, up to ten in the editor, eight filter types and per-channel bands on a draggable curve, presets, and Equalizer APO and AutoEq import and export), bs2b headphone crossfeed, convolution with an impulse response from a mono, stereo or true-stereo .wav or a .zip with one per sample rate, and a Mono switch for listeners who hear on one side only, which also works in exclusive mode, ASIO and on network players, where Windows' own does not. Their order can be changed, one automatic preamp keeps the whole chain from clipping, and changes are heard within a quarter of a second without a gap. Each output keeps its own DSP, as Roon keeps it per zone, except Mono, which is one switch for every output, and the EQ presets, which are shared: an output's settings copy another output's DSP or turn it off, and an output new to CamelPlayer starts with it off. While nothing changes the signal, playback stays bit-perfect.
- **Volume and ReplayGain:** volume stays fixed for your DAC or amplifier unless you choose software volume, whose vertical slider and mute open from the playback bar's volume button. A muted output is sent digital silence. ReplayGain plays tracks or albums (or either, by what the queue plays) at an even loudness from their tags; tracks without tags are analyzed in the background with EBU R128 while ReplayGain is on, and the results stay in the library.
- **Damaged files play on:** where part of a file is damaged, silence of the same length stands in for it, and a bar says from where.
- **Gapless playback** between tracks of the same format, and **crossfade** (1–10 s, off by default) at every other change of track, natural or chosen; an album played in order stays gapless.
- **Slow network sources play without breaks:** a file read slower than it plays, such as DSD256 from a NAS over Wi-Fi, is read ahead before it starts, with a notice of how long the wait is, and buffers again rather than play in pieces.
- **Network players:** UPnP AV and OpenHome players on your network, played at the source's format with raw DSD as DSF where they declare it, or as DoP or PCM as you set it, gapless through the player's next-track function or OpenHome playlist, and with their own remote, app and volume still working. Windows Firewall needs one rule for them, for this program on private networks only, which CamelPlayer offers to add.
- **AirPlay:** receivers of every maker, including HomePods, a HomePod stereo pair, receivers that ask for a password, a code they show or a paired sender, and TVs and Macs that play only AirPlay 2, at 44.1 kHz/16-bit stereo, unchanged for a CD-format source and through the conversion rule otherwise, over the same firewall rule. Receivers grouped into one zone play together in step, each with its own volume under the group's slider, and a single speaker can play the left or the right channel alone, so that two make a stereo pair.
- **HQPlayer:** HQPlayer on this computer or another as an output, as Roon uses it, each track streamed at the source's format, raw DSD as DSF or converted to PCM, for HQPlayer to upsample and filter, with what HQPlayer does shown in the signal path. Its volume can stay fixed, be CamelPlayer's software volume or be HQPlayer's own. HQPlayer on this computer is listed by itself, one on another computer once "Allow control from network" is on in HQPlayer, and either can be added by its address; one on another computer fetches the music through the same firewall rule as network players, which CamelPlayer offers to add.
- **Upsampling for each output:** follow the file, integer to the highest rate of the file's family, integer by 2×, 4× or 8×, any rate to the highest, or a set rate, with each output's own libsoxr filter (quality, linear, intermediate or minimum phase, and standard, steep or gentle passband). DSD converted to PCM follows it too.
- **DSD upsampling and PCM to DSD for each output:** DSD to the highest rate, by 2× or 4×, or to DSD128 or DSD256, and PCM files sent as DSD too, through CamelPlayer's own 5th- or 7th-order sigma-delta modulator, with the DSP and the volume acting on that DSD as well. DSD files can take the DSP at their own rate too, per output.
- **Output settings for each device:** a sample rate or upsampling, pre-decode amount, silence after a format change, device release after a pause, buffers, MMCSS priority, and ASIO and Kernel Streaming options.

### Zones

- **Every output a zone, as in Roon:** each output you turn on in Settings › Audio outputs, with a name of its own, is a zone with its own queue, volume, shuffle, repeat, crossfade, autoplay and DSP, and several zones play different music at once from one library, two DACs on this computer included. Each zone's queue comes back paused at the next start.
- **The zone picker** in the playback bar lists the zones with what each plays, and the window follows the one you choose while the others play on. **Transfer to** moves a queue to another zone from where you hear it, and **Pause all** pauses every zone, also from the tray menu and a hotkey. A device plays for one zone at a time, and the others say which zone has it.
- **Zone groups:** AirPlay receivers group into one zone that plays in step, and so do this computer's outputs, one DAC the clock and the others kept to it by drift correction, each with a delay to line it up by ear.
- **The computer stays awake** while any zone plays, whatever the output; the display may still sleep.

### Several computers

- **One computer plays, others control it:** the first-run guide sets a computer to play music or to control another CamelPlayer on the network, Windows or Mac, as a remote that shows the other computer's library, zones, queues and settings. Several Control points connect at once, each following a zone of its own, and what one does to the music another follows shows there with its name.
- **Pairing:** any computer on the network can control a CamelPlayer that allows it, or, once a switch in Settings is on, only with a six-digit code that the computer that plays or a paired one shows, and Settings › Connections lists the paired devices, each revocable. Other computers on the network find it by themselves; one on another subnet or over a VPN types its address.
- **Switching back and swapping:** a Control point plays music on its own computer again with its own library, queues and outputs as they were, and two computers that paired swap roles without a code. The two work together with the same version, and a Control point can update CamelPlayer on the computer it controls.

### Library

- **Local folders and NAS shares**, several added at once, scanned in the background at a scan speed you choose (low by default, so the NAS and the network stay free) and followed as files change, with Scan now and Scan this folder for a change a share did not report. A hard disk is read one file at a time so it does not seek back and forth, and a switch per folder does the same for a NAS of hard disks. Offline folders keep their tracks, and moved files keep their history, favorites and playlist entries.
- **Browsing:** Home, an album wall sorted by title, artist, year or date added, either way, artists, composers, genres, years, a sortable track list, album details by disc with format badges, and folder pages that play the whole folder and show each track's number and file name, all with covers. A folder page's trail starts with Folders, the list of every library folder. Album covers are sized so that every row fills the window. The Folders, Artists and Composers pages show a list or a grid, each page keeping its own choice: artists and composers in round pictures, folders with their covers or the folder icon.
- **CUE sheets:** an album kept as one file, with a `.cue` beside it or a sheet embedded in its tags, shows and plays as its tracks, gapless.
- **Albums put right by hand:** an album shown as two or more is merged from its menu, with the likely albums suggested first, and tracks are split into an album of their own or given a disc number, each undone as easily; kept in the library, never written to your files.
- **Library health** lists albums without a cover, tracks lacking a title, artist or album, albums whose track numbers skip or repeat, files that cannot be read, and duplicate tracks, identical files or rips of one recording, of which **Keep only this** hides the other copies without deleting them.
- **A jump bar** beside the album, artist, composer and genre lists goes straight to #, A–Z, kana or Han.
- **A folder tree** in foobar2000's style, if you turn it on in Settings: folders open in place with their track counts, tracks show their file names, and the tree opens as you left it.
- **Artist and composer pages:** their ten most played tracks, then their own albums and the albums they appear on, each with View all, so a singer's songs on someone else's album are one click away.
- **Artist pictures** on their page and beside their name in the Artists and Composers lists: a picture you choose, an `artist.jpg` in a folder named after them, or, if you allow it, a freely licensed one from Wikimedia Commons shown with its author and license, looked up in the background for every name. Without one, their initial stands in.
- **Every name in a credit counts:** "Aimer with chelly" or "A feat. B" lists each artist on its own, and each name on an album page and in the playback bar opens that artist.
- **Search** from the title bar (Ctrl+F) with suggestions as you type, including Chinese and Japanese, whole and leading matches first.
- **Discord**, once switched on: the playing track with its progress and the signal path's state on your profile, and its own cover if you allow a Cloudflare tunnel for it.

### Queue, playlists and favorites

- **A queue for each zone** with play next, add to the end, reordering, shuffle, repeat and history, restored at the next start. Every list marks the track it is on, and the album wall, the Folders page and the folder tree mark the album or folder that holds it; Go to playing (Ctrl+L) scrolls to it, opening the folders on the way. When it ends, autoplay goes on with library tracks like the ones you played, or random ones.
- **Playlists** made from any selection, with M3U8 import and export.
- **Favorite tracks, albums, artists and composers**, and smart lists: recently added, most played, last played, favorites, never played and a list for each of the last 12 months. A favorite artist is kept by name, so it stays one through rescans and moves.

### Listening

- **Now Playing** from a click on the playback bar, over the whole window as in Roon: the cover as large as the window allows, the format with its bit depth and sample rate or bitrate, the signal path's state and the track up next, on the artist's picture where there is one, and **Full screen** (F11) for a television or a second screen. Its **lyrics**, shown or hidden as you last chose, come embedded or from a `.lrc` beside the file, synced lines following what you hear with a translation under the same stamp lit together, a click on a line playing from there.
- **A waveform in the playback bar** as in Roon, from an audio analysis made at once for the playing track and in the background for the library, in a nightly window by default.
- **A sleep timer** pauses after this track, after this album or after a time, fading out where CamelPlayer sets the volume, with the time left beside the position.
- **File details** of any track in a window of its own: every text tag under each tag format the file carries, with its own key, a mark where the library shows a field otherwise, and the technical data, all selectable, with Open folder.
- **Home** shows this month's listening time, plays and most played album, and opens the **Listening** page: totals for today, this week, this month, this year and all time, a listening-time chart, the most played albums, artists and tracks, and the play history.

### Windows

- **The data folder on any drive of this computer:** Settings › About and maintenance moves the settings, library, covers and logs to a folder you choose, checking the copy before the old folder goes.
- **Media keys**, the volume flyout and the lock screen show and control the zone selected, and system-wide hotkeys can be changed.
- **The notification area** keeps CamelPlayer running after its window closes, and only one copy runs at a time. Closing the window pauses the zone it follows, unless other computers may control this one. **Start with Windows** in Settings › Interface starts it at sign-in in the notification area, paused; turn it off before deleting CamelPlayer's folder, as Windows otherwise keeps an entry for a program that is gone.
- **Light, dark and black themes** or the Windows setting, with Windows' accent colour, a preset or a colour of your own, Windows' contrast themes followed, and an English and Traditional Chinese interface.

### Mac

- **Page for page as on Windows**, in SwiftUI, with the Mac's own window buttons, menus and ⌘ shortcuts, and from macOS 26 its Liquid Glass on the playback bar and the sidebar.
- **Media keys** and Control Center's Now Playing show and control the zone selected, and system-wide hotkeys can be changed.
- **The menu bar icon** keeps CamelPlayer running after its window closes, and **Open at login** starts it there, paused.
- **NAS shares** are read as macOS mounts them in Finder.

### Reliability

- **Automatic updates** from GitHub Releases, checked and confirmed before installing, and undone if they fail.
- **An installation check** on the first start of each version repairs damaged or missing program files.
- **A file check** reads every file of the library to its end and each FLAC against its MD5, to find files a failing disk or a NAS damaged or cut short, giving way to playback, and if you like again each month while nothing plays.
- **Damaged data recovery:** settings come back from the previous start's copy and the library from its daily backup.
- **A diagnostic bundle** in Settings › About and maintenance collects what a problem report needs.

## Getting started

1. Download `CamelPlayer-<version>-win-x64.zip` from [GitHub Releases](https://github.com/pcjustin/CamelPlayer/releases), and if you like, check it against `CamelPlayer-<version>-SHA256SUMS.txt`.
2. Extract the whole zip to a folder you can write to and run `CamelPlayer.exe`. CamelPlayer is not code-signed, so Windows may ask you to confirm the first start.
3. The first-run guide sets whether this computer plays music or controls CamelPlayer on another, then the look, your music folders and the output.

CamelPlayer needs 64-bit Windows 10 version 1809 or later, or Windows 11. Settings, the library and logs are kept in `%LOCALAPPDATA%\CamelPlayer`.

On a Mac, CamelPlayer needs Apple silicon and macOS 14 or later:

1. Download `CamelPlayer-<version>-macos-arm64.dmg` and drag CamelPlayer into Applications, or on a standard account into the Applications folder of your home folder, so that updates need no password.
2. Open it. CamelPlayer is not registered with Apple, so macOS says it cannot check it: open System Settings › Privacy & Security and choose **Open Anyway**, once, with an administrator's password.
3. Allow Local Network when macOS asks, for network players, AirPlay and other computers. A NAS share is added once it is mounted in Finder (Go › Connect to Server).

The [user guide](guide/UserGuide.md#on-a-mac) has the rest of what differs on the Mac. To report a problem, open a GitHub issue and attach the diagnostic bundle from Settings › About and maintenance.

## Formats and outputs

| Format | Notes |
| --- | --- |
| FLAC | Complete decodes verify the STREAMINFO MD5. |
| WAV, AIFF | |
| ADPCM WAV (IMA, Microsoft) | A lossy source decoded to exact 16-bit PCM. |
| DTS-CD WAV | Played and downmixed only when conversion is allowed. |
| ALAC | |
| APE | Monkey's Audio, every compression level, 16- and 24-bit, made with version 3.93 or later. |
| AAC-LC, HE-AAC | Decoded to 24-bit PCM with encoder delay and padding trimmed. HE-AAC plays at its full rate, or at its core's rate when the file says so, v2 in stereo. Up to eight channels, also in a layout the file itself describes. AAC Main, SSR and LTP, coupled channels and packets of 960 frames are refused with a message. The sound of an MP4 video plays as a track. |
| MP3 | Decoded to 24-bit PCM with encoder delay and padding trimmed. A file without a Xing or Info header is listed with an estimate until it first plays to its end. MP3 inside an MP4 file is not supported. |
| DSF, DSDIFF | Raw DSD; DST-compressed DSDIFF is not supported. |

CamelPlayer decodes every format itself (`rust/camel_codecs`); nothing is handed to a decoder of the system.

Files are recognized by their content, not their extension. Mono files are copied to both channels bit for bit, and only stereo output is produced; a surround file plays only when downmixing is allowed (ITU-R BS.775).

| Backend | Bit-perfect | DSD | Notes |
| --- | --- | --- | --- |
| WASAPI exclusive (default) | Yes | DoP | Can follow the Windows default device; a device you chose pauses when it disappears. Late callbacks are reported. |
| WASAPI shared | No | To PCM only | Always goes through the Windows mixer, so it is shown as processed. |
| ASIO | Yes | Native or DoP | The ASIO callback thread joins MMCSS Pro Audio, and late callbacks are reported. |
| Kernel Streaming | Yes | DoP | Windows defines no Kernel Streaming DSD format. Late callbacks are reported. |
| CoreAudio exclusive (Mac) | Yes | DoP | Hog mode, the device's rate set to the file's, and late callbacks are reported; CoreAudio shared goes through the Mac's mixer and is shown as processed. |
| UPnP AV, OpenHome | To the player | DSF, DoP or to PCM | Streamed at the source's format; the highest rate and bit depth can be limited for a player that declares more than it plays. |
| AirPlay | CD format only | To PCM only | 44.1 kHz/16-bit stereo, over AirPlay 1, or AirPlay 2 for a receiver without AirPlay 1 and for Macs. A receiver plays about 2 seconds behind what is sent, and the position shown allows for it. |
| HQPlayer | To HQPlayer | DSF or to PCM | Streamed at the source's format for HQPlayer to process; gapless between tracks of one sample rate, without crossfade. |

Every output except AirPlay, HQPlayer and the shared modes can be given a highest PCM and a highest DSD sample rate, for a DAC or a converter that carries less than the device announces. PCM above the highest rate is resampled to the top rate of its own family, and upsampling goes no higher than it. DSD above the highest DSD rate is modulated again at that rate, so it stays DSD, with DSP bypassed, and is shown as processed.

AirPlay is a trademark of Apple Inc.

DoP needs a PCM rate of the DSD rate / 16, so DSD512 over DoP plays only where the device offers 1411.2 kHz. DSD becomes PCM only when you set a backend's DSD output to PCM or allow it after native DSD and DoP were refused: it is decimated to 352.8 kHz with a multistage FIR filter (100% modulation = 0 dBFS), resampled with libsoxr to 88.2, 176.4 or 352.8 kHz, or to the rate the output's upsampling picks, and quantized once. Allowed PCM conversions use libsoxr for resampling, with each output's own quality, phase and passband, and TPDF dither for a lower bit depth.

## Keyboard and mouse

| Keys | While CamelPlayer is in front |
| --- | --- |
| Space | Play or pause |
| Right-click the play button | Stop, which also lets a network player, an AirPlay receiver or HQPlayer go at once |
| Ctrl+→ / Ctrl+← | Next or previous track |
| Ctrl+Shift+→ / Ctrl+Shift+← | Forward or back 10 seconds |
| Alt+← or the mouse back button | Back, like the title bar's Back button |
| Ctrl+F | Search the library |
| Ctrl+L | Go to the playing track |
| F11 | Now Playing in full screen, or back in the window |
| Esc | Leave full screen, then close Now Playing |
| Alt+Enter | File details of the selected track |
| Delete | Remove the selected queue or playlist entries |
| Alt+↑ / Alt+↓ | Move the selected queue or playlist entries up or down |
| Ctrl-click, Shift-click | Select several rows for their right-click menu |

The system-wide hotkeys work in every program: Alt+Home plays or pauses and Alt+Page Up / Alt+Page Down go to the previous or next track, changeable in Settings › Interface › Hotkeys. On a Mac, ⌘ takes Ctrl's place, and the [user guide](guide/UserGuide.md#on-a-mac) lists what else differs.

## Building from source

On Windows, requirements:

- Windows x64; the application targets Windows 10 version 1809 or later.
- Visual Studio 2026 with the Desktop development with C++ workload, its C++ CMake tools for Windows and vcpkg package manager included, and Windows SDK 10.0.26100.0. The C++ WinUI app development tools component is not required.
- Rust stable with the `x86_64-pc-windows-msvc` target.
- Internet access for the first vcpkg, NuGet and Cargo restore, and at least 25 GB of free disk space. The first restore builds the native libraries, later builds use caches.

Run from the repository root:

```powershell
.\build.cmd                          # Release build and binary package
.\build.cmd -NoPackage               # Release build without the package
.\build.cmd -Configuration Debug     # Debug build (never packaged)
.\build.cmd -Test                    # Build and run ordinary tests
```

The executables are written to `build/<Configuration>/App/CamelPlayer.exe`, `build/<Configuration>/camelcli/camelcli.exe` and `build/<Configuration>/tests/tests.exe`. A Release build packages `dist/CamelPlayer-<version>-win-x64.zip` with the third-party source and symbol archives and `CamelPlayer-<version>-SHA256SUMS.txt` beside it.

CMake builds everything but the app: `CMakeLists.txt` holds the static libraries, the Rust Engine, `camelcli`, the updater and the tests, and `CMakePresets.json` one preset for each tree under `build/` (`Release`, `Debug`, `Asan`, `Ubsan`, `Fuzz`). It also restores the vcpkg libraries. The WinUI app, `src/ControlPoint/App.vcxproj`, is the one MSBuild project, which links what CMake built, so run `build.cmd` once before opening `CamelPlayer.slnx`. From a Visual Studio x64 developer prompt one target builds alone:

```powershell
cmake --preset Release
cmake --build build/obj/Release --target tests
```

On a Mac, with Apple silicon, Xcode 26 or later, CMake, Ninja and pkg-config (`brew install cmake ninja pkgconf`), Rust stable and a clone of vcpkg in `~/vcpkg` or where `VCPKG_ROOT` says:

```sh
sh build.sh                # Release build and dmg
sh build.sh -NoPackage     # Release build without the dmg
sh build.sh -Test          # Build and run ordinary tests, Swift ones included
sh build.sh -Sanitizers    # The checks every release needs
```

The app is written to `build/macos-release/CamelPlayer/CamelPlayer.app` and the package to `dist/CamelPlayer-<version>-macos-arm64.dmg`, with its checksum beside it. The package is signed with a certificate named CamelPlayer, or the one `CAMEL_SIGN_IDENTITY` names; without one it is signed ad hoc, for use on that Mac alone. `-Test` also runs the Engine's rendering under Homebrew LLVM's RealtimeSanitizer (`brew install llvm`), which ends the test when the thread that feeds the device allocates memory, takes a lock or reads a file. `-Sanitizers` runs the suite under AddressSanitizer, UndefinedBehaviorSanitizer and ThreadSanitizer and then the fuzzing, which needs Homebrew's LLVM, the nightly Rust toolchain and `cargo-fuzz`.

The Rust Engine is written to `build/cargo/release/camel_audio_engine.lib`, on a Mac `libcamel_audio_engine.a`. Its C ABI and the decoders' (`rust/camel_codecs`) are exported by that library. Every CMake program depends on it, so building any of them picks up a change to the Rust code.

The version comes from the `VERSION` file; the build puts it in the executable's file properties, Settings › About and maintenance and `camelcli --version`. Change it before tagging a release on GitHub (tag `v` followed by the version).

Each Windows build also writes `build/compile_commands.json`, and CMake writes the Mac's to `build/obj/macos-release/compile_commands.json`, so clangd (for example in VS Code; on a Mac with `--compile-commands-dir`) applies the repository's `.clang-tidy` checks and `.clang-format` style to the C++ in `src/`. Diagnostics are fixed in the code or the check configuration, never suppressed with `NOLINT`. Rust code is kept clean with `cargo fmt` and `cargo clippy -- -D warnings`.

## Testing

`.\build.cmd -Test` runs Clippy on the Rust code, any warning an error, the tests of every Rust crate (`cargo test --workspace` in `rust/`: the Engine and the decoders) and the ordinary C++ tests. `.\build.cmd -Sanitizers` runs the checks every release needs, each in a build of its own that never reaches the package: the C++ suite under MSVC AddressSanitizer and under clang-cl's UndefinedBehaviorSanitizer, `/analyze` on the annotated locks, Loom on the Engine's ring, Miri on its `unsafe` code, and ten minutes each of fuzzing on the format probe, the decoders and the UPnP, SSDP, mDNS and RTSP messages. It needs Visual Studio's "C++ Clang Compiler for Windows" component and the nightly Rust toolchain with Miri and `cargo-fuzz`. The shipped program stays built by MSVC. `.\build.cmd -Asan` and `.\build.cmd -Ubsan` run those two suites alone. Windows has no ThreadSanitizer; the Mac's `build.sh -Sanitizers` runs the shared code under it.

The disabled tests play audio on named devices, scan a NAS or read the network players on your network, and need local files under `testdata/` that are not distributed. Lower the volume, then run the hardware tests explicitly after building:

```powershell
.\build\Release\tests\tests.exe --gtest_also_run_disabled_tests --gtest_filter="*Hardware*"
```

NAS tests are also opt-in: set `CAMEL_NAS_ROOT` to an authorized share or album and select `LibraryNas.DISABLED_ReadOnlyFullAndIncrementalScan`. `LibraryNas.DISABLED_IsolatedChangesOverflowAndReconnection` and `LibraryNas.DISABLED_UniqueFingerprintsPreserveMoveHistory` create and remove their own temporary folders on that share, so run them only with permission to create files there. Their databases and reports stay under `build/testtmp/nas-library`.

[VALIDATION.md](VALIDATION.md) records the hardware, NAS and performance runs, and the limits they found.

## Command-line companion

`camelcli` is a development tool and is not included in the release.

```text
camelcli list-devices
camelcli play <file.flac> --backend ks --device 0
camelcli decode <file.flac>
camelcli capture <file.flac> out.raw
camelcli gen-test-audio [directory]
camelcli bench-decoders <directory> --runs 3   # every recognized format; pure decode, separate FLAC MD5, seek checks
```

`decode` checks decoder output against the STREAMINFO MD5, and `capture` compares the engine's output with an independent libFLAC decode. The generated test audio covers 16- and 24-bit FLAC at rates up to 768 kHz, plus damaged, truncated and missing-MD5 files.

## How it works

CamelPlayer runs as one process with these parts:

- **The control point**, the WinUI 3 application (`src/ControlPoint`) on Windows and the SwiftUI one (`src/MacApp`) on a Mac, sends versioned commands to the Server and shows its snapshots and events; command IDs and revisions keep stale updates from showing. On a computer that controls another, it drives that computer's Server through the same interface over the LAN, with the Server API that [guide/Server-API.md](guide/Server-API.md) describes, and its own process runs no library or output. Every list is virtualized over pages read off the UI thread, and each listing's order is built once per library revision, so a random page of 100k tracks takes about 3 ms and of 1,000 albums about 42 ms (p95, Release).
- **The Server** (`src/Server`) owns settings, device enumeration, the library and playback control, with an Engine session for each zone, and serves the Server API on the LAN while other computers may control it.
- **The Engine** (the Rust crate `rust/audio_engine`, hosted from `src/Engine`) owns every playback session. It asks the C++ decoder adapter for frames through a versioned callback ABI, enforces supported input, track ranges and seeking, pre-decodes into a ring buffer, converts to the device format (repacking, and resampling, downmixing, dither or DSD to PCM only when allowed) in a DSP stage that keeps only about 250 ms ahead of the device and, like the render callback, never touches the heap, runs the DSP chain there in 64-bit float (each track's ReplayGain, then EQ biquads, bs2b crossfeed and zero-latency partitioned FFT convolution in the user's order after one preamp, the mono mix, then the software volume, each change faded in), crossfades two tracks there with equal-power gains before that chain (at a track's end, or from where it plays on a manual change), packs native DSD or DoP, queues the next track for gapless playback and renders to the OutputBridge. For FLAC it reports whether the STREAMINFO frame count and MD5 were verified; the MD5 counts as verified only after a complete decode.
- **The OutputBridge** (`src/OutputBridge`) holds the WASAPI, ASIO and Kernel Streaming backends and, on a Mac, CoreAudio. ASIO uses an independent host implementation of the driver interface, so no Steinberg SDK is needed (ASIO is a trademark of Steinberg Media Technologies GmbH).
- Shared types and utilities live in `src/Common`, whose `platform` headers stand between shared code and the system (`msbuild/check-platform.ps1`, run by the Windows build, fails on shared code that calls Windows itself and is not listed in `msbuild/platform-remaining.json`; `cmake/check-includes.cmake`, run by every build, fails on an include of a module above, or of a system header outside the platforms' own files), the CLI in `src/Tools/camelcli`, the updater in `src/Updater` and the decoders in `rust/camel_codecs`. Tests are grouped into `tests/server_tests`, `tests/bridge_tests` and `tests/engine_tests`, and the Mac app's into `tests/mac_tests`.

**The library** normalizes overlapping folders and aliases, skips links (symbolic links, junctions and mount points) to avoid cycles while scanning cloud sync placeholders as the files they are, and indexes supported audio with image and LRC sidecars into SQLite. A CUE sheet, a `.cue` beside the audio file or else one embedded in it, cuts the file into its tracks, which play gapless; the whole file is then no track of its own. CamelPlayer reads tags with its own reader, including several artists, composers and genres, and FLAC STREAMINFO and Vorbis comments without a decoder. Artist and composer tags are kept as written, and the names they credit are derived from all of them together: `;` `、`, feat., ft., featuring, with and a bracket opening with one of those words always divide names, while `&` `,` `/` `:` `×` and the words x, and and vs divide them where at least one part also stands alone somewhere in the library, though never before a name opening with "The" after & or and, or before an instrument such as cello, so "22/7", "Bob Marley & The Wailers" and "Yo-Yo Ma, cello" stay whole. Case tells names apart, full- and half-width forms do not, and text in other brackets stays with its name. Names are derived again after each complete scan and whenever the rules change. Scans publish batches of 500 files, reread a file only when it changes, and group albums as each batch is written, so albums appear during the first scan; several folders scan at the same time. Folder monitoring coalesces changes for 2 seconds and rescans only the folders named, rescans fully after lost notifications, polls local folders every 30 minutes and network shares every 6 hours, or every 30 minutes once a scan has found an edit no notification named (a NAS may send none for a write that keeps a file's size, as a tag edited in its padding), and checks that each folder is reachable every 60 seconds. An incomplete or offline scan keeps the tracks it did not see; a complete scan marks missing files unavailable and, once they have been missing for 30 days, deletes them from the library with their plays, favorites and playlist entries.

**Moved files** keep their identity, statistics, favorites, playlist entries and queue entries. Local moves (NTFS and ReFS on Windows, APFS and HFS+ on a Mac) are matched by the volume, the file's ID on it and its creation time; moves on a NAS or across volumes need a unique fingerprint recorded before the file disappeared, a SHA-256 over the file size and its first and last 64 KiB, so fingerprinting reads at most 128 KiB per file. Each new or changed file is fingerprinted right after its tags are read, while its start is still cached, and fingerprinting waits while music plays from the same storage. Copies stay separate, and missing or ambiguous fingerprints keep separate identities. Move decisions wait for a complete scan.

**Covers** come from the first track's own folder (including CD subfolders), then its embedded front cover, then the parent of a disc folder; the playback bar prefers the playing track's embedded cover. WIC on Windows and ImageIO on a Mac make thumbnails up to 256 pixels in the background after a scan, with libwebp where the system cannot decode WebP, so browsing never reads covers from the music storage. They stay within a 512 MiB disk cache and a 32 MiB in-memory cache, and source images are limited to 32 MiB, 16,384 pixels a side and 40 million pixels.

**Search and sorting** normalize Chinese and Japanese text, with OpenCC dictionaries beside each executable, and sort with the collation of a pinned ICU release, the same on every platform. A sort tag garbled into question marks is ignored in favor of the name.

## Dependencies and licensing

The native libraries are restored through the pinned vcpkg manifest; libFLAC, LAME and libsndfile only write and check the tests' files and are not part of the program. The Rust Engine and decoders use no crates but the repository's own. The repository includes third-party license and notice snapshots and a [dependency inventory](third_party/dependencies.json); [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) lists what must accompany a release. To refresh the notice snapshots after restoring dependencies:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File msbuild/collect-licenses.ps1
```

Local planning documents, development probes, private test music, downloaded packages, build outputs and caches are kept out of Git, so GitHub's source archive of a release tag holds only the committed files, not the dependencies the package managers download.

CamelPlayer is licensed under the [Mozilla Public License 2.0](LICENSE). Versions published before the change to MPL-2.0 remain available under the GNU GPL version 3. Third-party components keep their own licenses; the root license does not relicense Microsoft binaries or replace LGPL, MPL, MIT, BSD or other notices. MPL-2.0 allows CamelPlayer to be combined with the Microsoft-licensed Windows App SDK and WinUI binaries, and no Steinberg ASIO SDK code remains, so no third-party GPL code blocks a binary release. Before every release, every dependency's version and license in the notices is checked against the inventory.

A binary release must come with access to the exact corresponding source, dependency changes and build information, and all required notices. Packaging also builds `CamelPlayer-<version>-win-x64-third-party-source.zip` with the exact sources of the LGPL and MPL libraries linked into the program, and [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md) explains how to rebuild against a modified one. `msbuild/check-licenses.ps1`, run by the Windows build and packaging scripts, fails on a file without the MPL-2.0 header or a dependency missing from the notices. Packaging prepares the files; it does not establish permission to redistribute or publish a release.

