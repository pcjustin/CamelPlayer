# Validation

This file records how each CamelPlayer release was checked beyond their ordinary automated tests: on audio hardware, on network players, in the app, on a NAS and for speed. Each section names when its run took place; later changes may have moved the numbers. The library performance runs were not repeated for 0.2.0, 0.2.1, 0.2.2, 0.3.0, 0.4.0 or 0.4.1, nor the NAS runs for 0.2.0, 0.2.1, 0.2.2, 0.3.0 or 0.4.1; the library performance runs were not repeated for 0.4.2 or 0.5.0 either, and the NAS playback load was not measured again for 0.6.0, whose NAS runs are the zones' (Zones). [README.md](README.md#testing) explains how to run the tests.

## Automated tests

On 2026-12-28, for 0.7.0 on the Mac, the release build was made from clean intermediates on the owner's MacBook Air M2 with macOS 27.2, and its run on `1a4677e8`, the commit the package comes from, passed all 1817 enabled C++ tests that run without their device or folder, 3 skipped, 231 Rust tests, two ignored, and 87 Swift tests; Clippy gave no warning.

The Mac's package was checked the same day: `CamelPlayer-0.7.0-macos-arm64.dmg`, 12,034,966 bytes, SHA-256 `3cc6352a44115594f6190caf5637fc282ee23812d89d5b009d4dbd95bafc2b42`. It matches its sums file and passes `hdiutil verify`; the app's signature holds, all 114 files of `install-manifest.txt` match by size and hash, the program is 0.7.0 for arm64 and macOS 14.0 or later, and the bundled documents are the repository's byte for byte. A search of the bytes of the image and of every file in it, in UTF-8 and UTF-16, found no home folder or private mail address of the build computer, and no name but the author's public one on GitHub. The app is signed with a certificate of the owner's own and not notarized by Apple, so macOS asks for Open Anyway at the first start. That first start was tried from an earlier package of the Mac app in a second, standard account of the same Mac on 2026-12-22.

The Mac has no earlier release, so the update was checked from a 0.6.4 build of the Mac app to this package, in a folder of its own, through a local stand-in for the release feed, on 2026-12-28. The Update button downloaded and installed it in about 5 s and the app started again by itself as 0.7.0, with its queue, the position of 0:16 and the muted volume kept and the changes shown; the updated app was the package's file for file, its signature held and no crash report was left. It then played a track, muted, to its end and went on into the next.

A package of 2026-12-27, from `623cfcd8`, crashed on the outputs page of Settings as the owner turned the DAVE on, and was replaced the same day by one from `b726edca`. SwiftUI read a text of the row at the wrong place in memory (OP-R355). A test that renames outputs on that page failed 19 times out of 20 before the fix and passed 50 times in a row after it; every page of Settings was then redrawn 40 times beside the main window while names, language and folders changed, twice over, without a crash. In that package's app, with the DAVE connected, the DAVE and the built-in speakers were turned on and off 13 times in all, with nothing playing.

The package from `b726edca` was replaced in turn by one from `30015b4b`, as the owner found that an output in use could not be deleted once it was unplugged: it lost its name and stayed (OP-R356). Five tests for it failed before the fix and passed 50 times in a row after it. In the packaged app, an output of a made-up device that is not connected, in use since the start, was deleted: it left the list, the Mac's default output took its place with its own queue, nothing played, and it did not come back after a restart. The DAVE itself was not unplugged for this. The package from `30015b4b` was replaced by one from `45dbc34a`, as the first computer now pairs without a code and two computers that work together need the same version (OP-R360, OP-R361). That one was replaced by this one on both platforms before it was published, for the question before deleting an output that plays, the Queue button on Now Playing and the letters beside the lists with larger text in Windows (OP-R365 to OP-R367). The first two were looked at on the Mac in the app, the question in both languages.

The Mac's tests were also run on GitHub's computers with macOS 15.8.3 and 26.7.3 on 2026-12-27, on the code of `1c699c77`. The app started, and the 84 Swift tests passed three times on each. Of the C++ tests, 1795 passed and 6 failed on macOS 15, and 1797 passed and 4 failed on macOS 26. Three failures on each look for devices on the local network, which those computers seem not to allow; this was not proven. The others were four tests that took a computer's speed for granted and one fault of the program, a helper's child that could outlive the helper; all are fixed in the package (OP-R353, OP-R354) and passed 50 times in a row or more on the MacBook Air, but were not run again on macOS 15 and 26. macOS 14 was not tried, as GitHub no longer offers it.

On 2026-12-28, for 0.7.0 on Windows, the release build was made from clean intermediates on the owner's Windows 10 PC, and its run on `45dbc34a`, the commit the package comes from, passed 1881 of the 1882 enabled C++ tests that run without their device or folder, the 100k-track library targets included, and 231 Rust tests, two ignored; Clippy gave no warning. The one left skips itself, as it reads the firewall's rule for a CamelPlayer.exe and the folder of the release build has none; the same day it passed in the repository's own build of `15aa9e47`, whose code is the package's.

Windows' package was checked the same day: `CamelPlayer-0.7.0-win-x64.zip`, 30,250,607 bytes, SHA-256 `22aa749a2fe2d3280efef6b37c445b05b04cf0303d734c58577677a48ec6928f`. Its three files match their sums, all 212 files of `install-manifest.txt` match by size and hash, the program is 0.7.0 and the build the tests ran on, the bundled documents are the repository's byte for byte, and no PDB, sanitizer runtime, test or FFmpeg file is in it. A search of the bytes of the three zips and of every file in them, in UTF-8 and UTF-16, found no home folder, account or private mail address of the build computer. Started through Explorer on an empty data folder, it showed the first-run guide and recorded the installation as checked for 0.7.0.

The update was checked from the published 0.6.4 to this package, in a folder of its own, through a local stand-in for the release feed, on 2026-12-28. The data folder was the demo library at library schema 32 and settings schema 5, with a queue of five tracks on the Windows default device's WASAPI output paused at 0:12 and every output muted at -80 dB in software. Settings › About › Check for updates offered 0.7.0, and the update downloaded, installed and restarted the player in 11 s, which showed the changes since 0.6.4. The folder then held the 213 files of the package, byte for byte, and nothing else; the library was at schema 33 with `library.db.v32.bak` beside it, and every setting was as before. The output came back with the same queue, paused at 0:12 and muted, and no crash dump was left. It then played the track, muted, to its end and went on into the next. The display was off during both of these runs, so the windows were read through UI Automation. Both were repeated the same evening with the display on and looked at: the six steps of the first-run guide, the update bar of 0.6.4, the notes shown after the update, Home and the new Settings, all as they should be; so were the English dialogs that update an older computer, with a published 0.6.4 on the same PC that was updated and connected again. With Windows' text size at 150% and 225%, the main pages and the seven pages of Settings, and at 225% also an album, the queue, Now Playing, the zone picker, the signal path, an output's settings and the first-run guide, stay readable, with one fault: the letters beside the Albums and Artists lists are cut off, slightly at 150% and by about half at 225%; 0.6.4 has the same fault. Other dialogs were not looked at so. With Windows' animations off, pages, the queue, Now Playing, the zone picker and a dialog open and close as they should. Both settings were put back.

On 2026-12-13, for 0.6.4, the release build was made from clean intermediates, and its run on `7c3f243` passed all 1824 enabled C++ tests that run without their device or folder, the 100k-track library targets included, and the Rust tests of every crate: 137 Engine tests, two ignored, 364 and 14 DTS decoder tests and its one doc test, and 6 Symphonia bridge tests. The commits after it change the changelog twice and the Control point's DSP summary (`9bd0f31`, OP-R200), code no test runs, so the app alone was built again and the package made again on `120a4de`, the commit the release's package comes from. No Debug run was made for 0.6.4.

The package was checked the same day: its three files matched their SHA-256 sums, the 254 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.6.4 and is the build the app was checked on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it showed the first-run guide and recorded the installation as checked for 0.6.4. The package of `120a4de` differs from the one of `9bd0f31` checked below by `CHANGELOG.md` alone.

The update was checked from the packaged 0.6.3 to the packaged 0.6.4 of `9bd0f31`, in a folder of its own, through a local stand-in for the release feed, on 2026-12-13. The data folder was the demo library at library schema 32 and settings schema 5, with a track of Midnight Freight on the Windows default device's WASAPI zone paused at 0:14, repeat one, shuffle on and every output muted at -80 dB in software. Settings › About › Check for updates offered 0.6.4, and the update downloaded, installed and restarted the player in 21 s, which showed the changes since 0.6.3. The folder then held the 254 files matching the manifest and nothing else; the library stayed at schema 32 and the settings at schema 5. The zone came back with the same track paused at 0:14, repeat one, shuffle on and its volume muted. The same check on the package of `93eae73`, before the DSP summary's fix, had passed the same way.

On 2026-12-06, for 0.6.3, the release build was made from clean intermediates, and its run on `6f380d7`, the commit the package was made from, passed 1724 of the 1725 enabled C++ tests that run without their device or folder, the 100k-track library targets included, and the Rust tests of every crate: 136 Engine tests, two ignored, 364 and 14 DTS decoder tests and its one doc test, and 6 Symphonia bridge tests. The one failure was a zone test sending a player's pause before the player had subscribed to its transport; the test now waits for the subscription (`f32d920`) and passed ten runs in a row. The release commit differs from `6f380d7` by that test, the README's screenshots and two test-only fixes for AddressSanitizer (Sanitizers), so neither the Release suite nor the package was made again, and the package of `6f380d7` is the release's. No Debug run was made for 0.6.3.

The package was checked the same day: its three files matched their SHA-256 sums, the 251 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.6.3 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it showed the first-run guide and recorded the installation as checked for 0.6.3.

The update was checked from the packaged 0.6.2 to the packaged 0.6.3, in a folder of its own, through a local stand-in for the release feed, on 2026-12-06. The data folder was the demo library that the packaged 0.6.2 had upgraded to library schema 30 and settings schema 5, with a queue of five tracks of Midnight Freight on the Windows default device's WASAPI zone paused at 0:50, repeat one and every output muted at -80 dB in software. Settings › About › Check for updates offered 0.6.3, and the update downloaded, installed and restarted the player in 12 s, which showed the changes since 0.6.2. The folder then held the 251 files matching the manifest and nothing else; the library was at schema 32 with `library.db.v30.bak` beside it, and the settings stayed at schema 5. The zone came back selected with the same five tracks, paused at 0:50, repeat one and its volume muted.

On 2026-12-02, for 0.6.2, the release build was made from clean intermediates, and its run on `add4406`, the commit the package was made from, passed all 1685 enabled C++ tests that run without their device or folder, 16 skipped, the 100k-track library targets included, and the Rust tests of every crate: 136 Engine tests, two ignored, 364 and 14 DTS decoder tests and its one doc test, and 6 Symphonia bridge tests. No Debug run was made for 0.6.2.

The package was checked the same day: its three files matched their SHA-256 sums, the 251 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.6.2 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it showed the first-run guide and recorded the installation as checked for 0.6.2.

The update was checked from the packaged 0.6.1 to the packaged 0.6.2, in a folder of its own, through a local stand-in for the release feed, on 2026-12-02. The data folder was a copy of the one 0.6.1's own update check had left: library schema 28 and settings schema 5, a queue of five tracks on the DAVE's ASIO zone paused at 0:50, repeat one and every output muted at -80 dB in software. The offer showed at the start, and the update downloaded, installed and restarted the player, which showed the changes since 0.6.1. The folder then held the 251 files matching the manifest and nothing else; the library was at schema 30 with `library.db.v28.bak` beside it, and `settings.json` was byte for byte the file 0.6.1 had left. The DAVE's ASIO output came back as the zone selected, with Walking Uptown current and paused at 0:50, repeat one as it was, and its volume muted.

On 2026-11-29, for 0.6.1, the release build was made from clean intermediates, and its run on `a000d27`, the commit the package was made from, passed all 1658 enabled C++ tests that run without their device or folder, 16 skipped, the 100k-track library targets included, and the Rust tests of every crate: 135 Engine tests, two ignored, 364 and 14 DTS decoder tests and its one doc test, and 6 Symphonia bridge tests. No Debug run was made for 0.6.1.

The package was checked the same day: its three files matched their SHA-256 sums, the 251 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.6.1 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it showed the first-run guide and recorded the installation as checked for 0.6.1.

The update was checked from the packaged 0.6.0 to the packaged 0.6.1, in a folder of its own, through a local stand-in for the release feed, on 2026-11-29. The data folder was the one 0.6.0's own update check had left: library schema 28 and settings schema 5, a queue of five tracks on the DAVE's ASIO zone paused at 0:50, shuffle, repeat one, crossfade at 4 s, autoplay off and every output muted at -80 dB in software. The offer showed at the start, and the update downloaded, installed and restarted the player, which showed the changes since 0.6.0. The folder then held the 251 files matching the manifest and nothing else; the library stayed at schema 28 and `settings.json` was byte for byte the file 0.6.0 had left. The DAVE's ASIO output came back as the zone selected, with the same five tracks, Walking Uptown current and paused at 0:50, its order, shuffle and repeat one as they were, and its volume muted.

The data folder's move was checked on that updated copy the same day, with a registry key of the test's own (`CAMELPLAYER_KEY`) naming a copy of its data folder, so the user's own choice was left alone. This computer has one drive, so the other drive was a drive letter of its own, `M:`, made with `subst` over a folder of `C:`. **Move…** refused a folder that did not exist in the folder picker, which is Windows' own; on an empty `M:\CamelPlayer data` it asked to move 2.5 MB, restarted, copied the data there and recorded the move in the log, and the key then named `M:\CamelPlayer data`. All 30 files that were not open while the player ran were the same, byte for byte, as before the move, and the old folder was left empty. The restarted player, and a new start through Explorer after it, read the data from `M:`: Settings › Reset and data showed it, and the library's 88 tracks, the DAVE's zone with Walking Uptown paused at 0:50, repeat one and the muted volume were all there.

On 2026-11-26, for 0.6.0, the release build was made from clean intermediates, and its run on `178dc5d`, the commit the package was made from, passed all 1619 enabled C++ tests, the 100k-track library targets included, and the Rust tests of every crate: 135 Engine tests, two ignored, 364 and 14 DTS decoder tests and its one doc test, and 6 Symphonia bridge tests. The three commits after it, made for the sanitizer checks below, change two SAL lock annotations, which expand to nothing outside `/analyze`, and six test files: two copy the zone they read rather than keep a reference into a snapshot that was a temporary, and four time limits change only under AddressSanitizer. The release checks rerun only what a late change touches, so neither the Release suite nor the package was made again, and the package of `178dc5d` is the release's. No Debug run was made for 0.6.0.

The package was checked the same day: its three files matched their SHA-256 sums, the 251 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.6.0 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it showed the first-run guide, whose first page asks how this computer uses CamelPlayer, and recorded the installation as checked.

The update was checked from the packaged 0.5.1 to the packaged 0.6.0, in a folder of its own, through a local stand-in for the release feed, on 2026-11-26. The data folder was a copy of the demo library that 0.5.1 had started on first, upgrading it to library schema 25 and settings schema 4, with a queue of five tracks on the DAVE's ASIO output, shuffle and repeat one turned on in 0.5.1's window, crossfade on at 4 s, autoplay off and the volume in software at -80 dB, muted. The offer showed at the start, and the update downloaded, installed and restarted the player, which showed the changes since 0.5.1. The folder then held the 251 files matching the manifest and nothing else; the library was at schema 28 with `library.db.v25.bak` beside it, and the settings at schema 5 with `settings.json.v4.bak`, byte for byte the file 0.5.1 had left. The DAVE's ASIO output came back as the zone selected, with the same five tracks and current track, paused at 0:50 as it was left, shuffle, repeat one, crossfade at 4 s and autoplay off as its zone's own, and its volume muted at -80 dB.

A program file deleted from that updated folder was found by 0.6.0's installation check, whose offer now reads "1 file of CamelPlayer 0.6.0 does not match the release", and repaired from the offer by 0.6.0's own updater, which fetched the release by its tag, restarted the player with "CamelPlayer was repaired" and left the 251 files matching the manifest and nothing else. The updater is unchanged since 0.5.1, whose updates under Program Files were checked, so that check was not repeated.

On 2026-11-22, for 0.5.1, the release build was made from clean intermediates and its run on `15f1999`, the commit the package was made from, passed all 1404 enabled C++ tests, the 100k-track library targets included, and the Rust tests of every crate: 132 Engine tests, two ignored, 364 and 14 DTS decoder tests and its one doc test, and 6 Symphonia bridge tests. The first run, on `7464507`, failed one test, which looked a moved file up after the folder watch could mark it unavailable; the test takes the file's id first in `2104478`, on which every test then passed, and `15f1999` changes one wait for `/analyze` (Sanitizers). No Debug run was made for 0.5.1.

The package was checked the same day: its three files matched their SHA-256 sums, the 250 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.5.1 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it showed the first-run guide and recorded the installation as checked.

Updates were checked from a packaged build to a packaged build, the packaged 0.5.0 updated to the packaged 0.5.1 from its offer through a local stand-in for the release feed, then a deleted program file repaired from the repair offer, which 0.5.1's own updater installs. Each offer showed at the start, and each restarted player came back on its own test data folder:

- in a folder of its own, on 2026-11-22: the update upgraded the demo library and kept `library.db.v23.bak`, and the update and the repair each left the 250 files matching the manifest and nothing else in the folder;
- in a folder under Program Files, which needs administrator rights, on 2026-11-22: 0.5.0's updater and then 0.5.1's, whose run as administrator now installs only into its own folder, asked for them, the owner allowed each in the UAC prompt, and both left the 250 files matching the manifest, with no backup or journal left.

These checks and the NAS runs below used the package made from `2104478`; the released one, from `15f1999`, differs only by that commit's one wait.

On 2026-11-20, for 0.5.0, a full Release run of the release build passed all 1318 enabled C++ tests, the 100k-track library targets included, and 126 Rust Engine tests passed, two ignored, on the code of `18b96de`. The two commits after it change three test files only, whose 83 tests passed again on `9a1ba08`, the commit the package was made from. No Debug run was made for 0.5.0.

The package was checked the same day: its three files matched their SHA-256 sums, the 250 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.5.0 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it recorded the installation as checked for 0.5.0, and left through the tray's Exit at 12 s it exited in 1.6 s.

Updates were checked from a packaged build to a packaged build, the packaged 0.4.2 updated to the packaged 0.5.0 from its offer through a local stand-in for the release feed, then a deleted program file repaired from the repair offer, which 0.5.0's own updater installs. Each offer showed at the start, and each restarted player came back on its own test data folder:

- in a folder of its own, on 2026-11-20: the update and the repair each left the 250 files matching the manifest and nothing else in the folder;
- in a folder holding two other files, on 2026-11-20: the update and the repair each left the 250 files matching and the two other files unchanged;
- in a folder under Program Files, which needs administrator rights, on 2026-11-19, from a package made from `7efa36e`: 0.4.2's updater and then 0.5.0's asked for them, the owner allowed each in the UAC prompt, and both left the 250 files matching the manifest, with no backup or journal left. The updater's code has not changed since; the dialog after an update now closes the changelog before it shows (`5f609a8`), which the two checks above ran.

On 2026-11-15, for 0.4.2, a full Release run of the release build on `4b8f038`, rebuilt from clean, passed all 1140 enabled C++ tests, the 100k-track search latency target included, and 113 Rust Engine tests passed, one ignored. The package was then made again on `ceabcc9`, which changes only CHANGELOG.md. No Debug run was made for 0.4.2: the disk had no room for a Debug build.

The package was checked the same day: its three files matched their SHA-256 sums, the 250 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.4.2 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it recorded the installation as checked for 0.4.2, and left through the tray's Exit at 12 s it exited in 1.4 s.

Updates were checked from a packaged build to a packaged build on 2026-11-15, the packaged 0.4.1 updated to the packaged 0.4.2 from its offer through a local stand-in for the release feed, then a deleted program file repaired from the repair offer, which 0.4.2's own updater installs:

- in a folder of its own: the update and the repair each left the 250 files matching the manifest, with no backup or journal left;
- in a folder holding other files: the update deleted the two other files, as 0.4.1's updater does with everything beside it; the repair by 0.4.2's updater kept both, unchanged. The 0.4.2 changelog tells users of 0.4.1 to move CamelPlayer to a folder of its own first;
- in a folder under Program Files, which needs administrator rights: 0.4.1's updater and then 0.4.2's asked for them, the owner allowed each in the UAC prompt, and both left the 250 files matching the manifest, with no backup or journal left.

On 2026-11-10, for 0.4.1, a full Release run of the release build on `49c54d8` passed all 976 enabled C++ tests, the 100k-track search latency target included, and all 97 Rust Engine tests passed. No Debug run was made for 0.4.1.

The package was checked the same day: its three files matched their SHA-256 sums, the 250 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.4.1 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it recorded the installation as checked for 0.4.1, and closed through the tray at 12 s it exited in 1 s.

On 2026-11-09, for 0.4.0, a full Release run of the release build on `f839cdf` passed all 976 enabled C++ tests, the 100k-track search latency target included, and all 97 Rust Engine tests passed. Two tests changed after it, in `6456d47`, for the AddressSanitizer run below; the program did not. No Debug run was made for 0.4.0.

The package was checked on 2026-11-10: its three files matched their SHA-256 sums, the 250 installed files matched `install-manifest.txt` by path, size and hash, the program reports version 0.4.0 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started through Explorer on an empty data folder, it recorded the installation as checked for 0.4.0, and closed through the tray at 12 s it exited in 2 s.

On 2026-11-08, for 0.3.0, a full Release run of the release build passed all 904 enabled C++ tests, the 100k-track search latency target included, and all 95 Rust Engine tests passed. The whole Rust workspace passed 826 tests; the one left out is a measurement of the DSD remodulator, run by hand. No Debug run was made for 0.3.0.

The package was checked the same day: its three files matched their SHA-256 sums, the 250 installed files matched `install-manifest.txt`, the program reports version 0.3.0 and is the build the tests ran on, and no PDB, sanitizer runtime, test or FFmpeg file is in it. Started on an empty data folder and closed through the tray at 6–20 s, it exited cleanly every time. Before the fix to exiting, 3 of 8 such runs crashed on exit.

## Sanitizers

On 2026-12-26, for 0.7.0 on the Mac:

- the whole suite under AddressSanitizer and under UndefinedBehaviorSanitizer, on `cf057eb`: 1789 C++ and 79 Swift tests pass in each;
- the whole suite under ThreadSanitizer, on `da7a697`: 1789 C++ and 79 Swift tests pass, with one report that is not a fault of CamelPlayer: two threads writing each its own `errno`, whose place macOS gives to a later thread once the first has ended, which the tool does not follow. A few lines of C++ that only set `errno` in detached threads give the same report. A first run, on `cf057eb`, named no race and failed one test, by the test's own fault (OP-R337), since fixed;
- the 11 fuzz targets for 10 minutes each, with nothing found.

They were not run whole again for what was changed after them. On 2026-12-27 the tests of the parts changed since were run under each of the three on `1c699c77`, with nothing reported; the last fix, of a helper's child (OP-R353), came after that. On 2026-12-28 the Server, remote, pairing, update, zones, outputs, settings, scanner and child process tests, 608 in C++, and all 85 in Swift were run under each of the three on `963ceea3`: all pass, nothing under AddressSanitizer and UndefinedBehaviorSanitizer, and four reports under ThreadSanitizer, each the `errno` of an ended thread as above.

On 2026-12-27 and 28, for 0.7.0 on Windows, the whole suite passed under AddressSanitizer and under UndefinedBehaviorSanitizer on `10b2449a`, 1868 tests in each and two skipped, with no report. One timed test took 106 ms of its 100 while three parts of the suite ran at once, and passed three times of three alone. `/analyze` found nothing in the annotated locks. Loom, Miri and the 11 fuzz targets, for 10 minutes each, had passed on 2026-12-26, and their code is the same since. For the deletion of an unplugged output in use (OP-R356), which came after, the 723 tests of the outputs, zones, server, queues, players and settings ran again under both on `a1e53546` on 2026-12-28, and passed with no report. For the pairing without a code and the same version on both computers (OP-R360, OP-R361), which came later that day, those tests and the ones of pairing, remote control and updates, 841 in all, ran under both on `15aa9e47`, the package's code, and passed with no report.

On 2026-12-13, for 0.6.4, every check passed on the code of `8f5f31f`, and the two suites again on `0354a2c`, which adds Mono to a test's list of settings that Reset playback restores; later commits change the changelog and the Control point's DSP summary only:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under AddressSanitizer in 2,852 s and under UndefinedBehaviorSanitizer in 1,590 s, on `0354a2c`; on `8f5f31f` both had failed that one test alone;
- four fuzz targets for 603 s to 1,100 s each, none failing;
- `/analyze` on the annotated locks in 354 s, with no finding, now that vcvars64's complaint about vswhere is kept out of its output (`d5e4419`).

On 2026-12-06, for 0.6.3, every check passed on the code of the release:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under UndefinedBehaviorSanitizer in 3,926 s, and under AddressSanitizer in 2,830 s with the fixes below;
- four fuzz targets for 607 s to 1,279 s each, none failing;
- `/analyze` on the annotated locks, with no finding.

As for 0.6.2, `/analyze` passed once the Visual Studio Installer folder was on the path. The AddressSanitizer runs found two faults in tests, each now its own commit: a test of superseded generations listened before the Server's first snapshot and could miss it (`2365ab5`, then 200 runs in a row passed in Release), and the 100k-track search and browse targets of 100 ms, met in Release, are now scaled under AddressSanitizer like the other time limits (`e6f32fe`; a warm first page took 102.5 ms). Three timing tests and the removal of a large queue's root over the remote link failed once on load alone and passed three times in a row alone. One run stopped when the disk filled and was run again after the build outputs were cleared. A test that crashes on purpose, `CrashDump.ACrashThatHoldsTheHeapEndsWithoutWaitingForItsDump`, leaves its child process running under AddressSanitizer, which holds the test program open until it is ended.

On 2026-12-02, for 0.6.2, every check passed on the code of `69518ed`, which `add4406` changes only by the version, the changelog and the README:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under UndefinedBehaviorSanitizer in 3,747 s, and under AddressSanitizer in 2,975 s;
- 600 s each of fuzzing: the DTS frame reader, the format probe, the network messages and the Server API's, and the zip reader, none failing;
- `/analyze` on the annotated locks, with no finding.

The first run of `/analyze` stopped before it compiled, as the Visual Studio Installer folder, where `vcvars64.bat` finds `vswhere.exe`, was not on the path; with it on the path the check passed. The first AddressSanitizer run failed one test whose output was not kept; the suite then passed whole under AddressSanitizer, with nothing changed.

On 2026-11-29, for 0.6.1, every check passed, Loom, Miri, UndefinedBehaviorSanitizer and fuzzing on the code of `47251f1`, and `/analyze` and AddressSanitizer again on that of `2244f31`, after the fixes for two of them:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under UndefinedBehaviorSanitizer in 3,797 s, and under AddressSanitizer in 2,750 s;
- 600 s each of fuzzing: the DTS frame reader, the format probe, the network messages and the Server API's, and the zip reader, none failing.

`/analyze` stopped at a parameter of `PlayerVolume` named as the member it sets (C4458); renamed in `750372b`, after which `/analyze` on the annotated files reported nothing. The first AddressSanitizer run failed one test, which checks that a network player that fetched its track again is kept full: it read 12 bytes of the second fetch and closed it, so the player's buffer could grow only through writes into a closed connection, which AddressSanitizer's pace let fail. In `2244f31` the test reads on as a player filling its buffer does; seen to fail with the fix it checks taken out, the network output's 54 tests then passed three times in a row under AddressSanitizer, and the whole suite then passed under it. The player itself did not change.

On 2026-11-26, for 0.6.0, every check passed on the code of `153ca7f`, the Rust code being that of `178dc5d`, after the fixes that two of them found:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under UndefinedBehaviorSanitizer, 1617 of 1619 tests in 1,383 s, and under AddressSanitizer 1616 in 2,709 s, with two skipped in both: the Control Flow Guard check, which only a release build can pass, and the network players' firewall check, which needs the rule for that build's program. The one test that failed under AddressSanitizer, a wait of five seconds for a Control point's snapshot of a 2,000-entry queue, scales there in `153ca7f`, after which the Server API's 19 tests passed in 17 runs in a row under AddressSanitizer. In one of those runs another of them, which compares each library call's answer through the API with the Server's own, found one answer different; it did not recur in 22 more runs and is a task of its own;
- 600 s each of fuzzing: the DTS frame reader 52,945 runs, the format probe 54,439, the network messages and the Server API's 244,857 and the zip reader 2,630,261, none failing.

`/analyze` could not compile `LocalServer.cpp`: the lock annotation of the observers' list stood after the member function's `const`, where an ordinary build expands it to nothing. Moved before the declaration in `8ad280b`, it let `/analyze` read the AirPlay group's asking name, which both callers read under the group's lock, as read without it; its annotation now names that lock, and `/analyze` on the four files then reported nothing. The first AddressSanitizer run stopped at a test that kept a reference into a zone of a snapshot that was a temporary, so the tests after it did not run; `3d9679d` fixes that test and a second one of the same pattern, and makes three time limits that stand for an algorithm's cost, a two-character search, the look for moved files and the wait for a sort key rebuild, scale under AddressSanitizer, as the others do. UndefinedBehaviorSanitizer and the second AddressSanitizer run ran on that code. The crash dump test's child, crashed under AddressSanitizer, stayed as a process without threads that held `tests.exe` until it was ended.

On 2026-11-22, for 0.5.1, 8 of the 9 checks passed, the C++ suite under AddressSanitizer, Loom and Miri on `2104478`, and the builds made after the fix below, for UndefinedBehaviorSanitizer and fuzzing, on the code of `15f1999`:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under AddressSanitizer, 1403 tests in 3,182 s, and under UndefinedBehaviorSanitizer, the same 1403 in 2,954 s, with no test left out but the Control Flow Guard check, which only a release build can pass;
- 600 s each of fuzzing: the DTS frame reader 63,208 runs, the format probe 61,120, the network messages 343,674 and the zip reader 834,155, none failing.

`/analyze` read the wait of the deferred library worker added for 0.5.1, a predicate lambda reading the worker's queue and stop flag, as reading them without the lock: two findings in `LocalServer.cpp`. The wait is a loop under the lock in `15f1999`, as the other waits of the annotated files are, after which `/analyze` on the four files reported nothing.

On 2026-11-20, for 0.5.0, on `111621b`, 6 of the 9 checks passed:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- 600 s each of fuzzing: the DTS frame reader 74,844 runs, the format probe 68,618, the network messages 471,260 and the zip reader 5,575,991, none failing.

`/analyze` read the conditional throw of a refused AirPlay group's error, under the group lock in `LocalServer::airplayOutput`, as releasing the lock twice; two ifs throw the same errors in `4b79109`. UndefinedBehaviorSanitizer stopped the suite at three test helpers that read a DSF's 64-bit fields at misaligned offsets, fixed in `5207051`, `fcd8ced` and `9a1ba08`; the program reads none that way. Under AddressSanitizer 23 AirPlay tests failed on time alone, with no ASan error: the pairing's big-number arithmetic runs about 25 times slower there (SRP 4 s against 170 ms), so a fake receiver's pairing outlasted the tests' short timeouts and a receiver being paired went stale in the finder. `18b96de` makes those waits 25 times as long under ASan only; the longer run then reached a file details test more than 10 minutes after the file it copies was made, and `fcd8ced` dates the copy as it is made. `/analyze` passed on `18b96de`, the suite under AddressSanitizer, 1318 tests, on `fcd8ced`, and the suite under UndefinedBehaviorSanitizer, 1318 tests, on `9a1ba08`.

On 2026-11-15, for 0.4.2, on `ea54a23` with the version, changelog and guide changes of `4b8f038`, 7 of the 9 checks passed:

- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under UndefinedBehaviorSanitizer, all 1139 tests then enabled;
- 600 s each of fuzzing: the DTS frame reader 69,249 runs, the format probe 69,101, the network messages 411,744 and the zip reader 13,023,835, none failing.

`/analyze` found `NetworkOutput::finish` reading the format without saying it holds the lock, which each of its three callers does; the annotation was added in `13d0f0a`. Under AddressSanitizer three tests added since 0.4.1 failed on the instrumentation alone, and join the two time limits left to the Release suite: a queue of unavailable entries at 1.19 s against its 1 s limit, the too-long impulse response growing the process by 120 MB against 100 MB with ASan's quarantine, and the crash that holds the heap, whose dump writer ASan's heap hooks block only after it has suspended the crashed thread (the Release build ends that crash in 2.4 s). On `13d0f0a` `/analyze` and the suite under AddressSanitizer, 1134 tests, passed.

On 2026-11-10, for 0.4.1, on `49c54d8`, all 8 checks passed in 6,136 s:

- `/analyze` on the four files with annotated locks;
- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under AddressSanitizer, 974 tests, the 100k-track latency target and the whole-library queue's time limit left out;
- the C++ suite under UndefinedBehaviorSanitizer, all 976 tests;
- 600 s each of fuzzing: the DTS frame reader 66,243 runs, the format probe 68,824 and the network messages 180,014, none failing.

On 2026-11-09, for 0.4.0, on `f839cdf` with VERSION at 0.4.0, 7 of the 8 checks passed in 3,086 s:

- `/analyze` on the four files with annotated locks;
- Loom on the Engine's ring, and Miri on the DTS and DSD-to-PCM C ABIs and the ring;
- the C++ suite under UndefinedBehaviorSanitizer, all 976 tests;
- 600 s each of fuzzing: the DTS frame reader 54,171 runs, the format probe 59,522 and the network messages 165,462, none failing.

The C++ suite under AddressSanitizer stopped on a use after scope in a test helper: the engine calls a copy of its listener outside its lock, and the helper that records the first started snapshot was destroyed while such a call wrote into it. With the helper's state shared with the listener, and a first-scan test given the High scan speed it had before Low became the default, the suite under AddressSanitizer passed on `6456d47` on 2026-11-10, 974 tests in 857 s, the same two time limits left out; the seven test files that use the helper had passed 20 runs in a row under it. Two runs between failed on time limits only, the first-scan test and once an AirPlay group test, while a stray search held one of the cores; each passed alone.

From 0.3.0 on, every release runs `build.ps1 -Sanitizers` before it is published. On 2026-11-08, for 0.3.0, on `cf62206` with VERSION at 0.3.0, the code of the release, all 8 checks passed in 4,820 s:

- `/analyze` on the four files with annotated locks;
- Loom on the Engine's ring, and Miri on the DTS C ABI and the ring;
- the C++ suite under AddressSanitizer, 902 tests: the 100k-track latency target and the whole-library queue's time limit are left out, as an instrumented build does not meet them and the Release suite holds them;
- the C++ suite under UndefinedBehaviorSanitizer, all 904 tests;
- 600 s each of fuzzing: the DTS frame reader 68,091 runs, the format probe 67,995 and the network messages 211,670, none failing.

Two earlier runs that day also passed all 8: on `52449ef`, before Symphonia left FLAC covers out, in 4,884 s, and on `c245561`, before the three fixes ahead of that; `/analyze` had found a local variable shadowing another in `LocalServer.cpp`, renamed in `c245561`. A first run before that stopped in the AddressSanitizer step when the disk filled.

## Hardware

On 2026-12-27, before 0.7.0, the 98 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice on the build of `635ea926`, in 286 s and 267 s, HQPlayer closed; the network-player cases read the Essential Bravo (the KECES) and the DMP-A6 as UPnP AV, took each one's events and sent them nothing. They were not run again for the changes made after that build.

On 2026-12-13, before 0.6.4, the 118 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice on the build of `7c3f243`, in 346 s and 330 s, HQPlayer closed; the network-player cases read the Essential Bravo (the KECES) and the Chord Poly as UPnP AV, took each one's events and sent them nothing; the DMP-A6 was switched off. The AirPlay receiver tests and the zone tests that play on the network players, the HomePods or HQPlayer, or from the NAS were left out, as for 0.6.3.

On 2026-12-06, before 0.6.3, the 118 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice on the build of `6f380d7`, the release's, in 345 s and 327 s; the network-player cases read the Essential Bravo (the KECES) and the DMP-A6 as UPnP AV, took each one's events and sent them nothing. The AirPlay receiver tests and the zone tests that play on the network players, the HomePods or HQPlayer, or from the NAS were left out, as for 0.6.2.

On 2026-12-02, before 0.6.2, the 118 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice on the build of `add4406`, the release's, in 344 s and 330 s; the network-player cases read the Essential Bravo (the KECES) and the DMP-A6 as UPnP AV, took each one's events and sent them nothing. The AirPlay receiver tests and the zone tests that play on the network players, the HomePods or HQPlayer, or from the NAS were left out, as for 0.6.1.

On 2026-11-29, before 0.6.1, the 118 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice on the build of `a000d27`, the release's, in 345 s and 330 s; the network-player cases read the Essential Bravo (the KECES) and the DMP-A6 as UPnP AV, took each one's events and sent them nothing. The AirPlay receiver tests and the zone tests that play on the network players, the HomePods or HQPlayer, or from the NAS were left out, as for 0.6.0.

On 2026-11-26, before 0.6.0, the 118 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice on the build of `178dc5d`, the release's, in 350 s and 333 s; the network-player cases read the Essential Bravo (the KECES) and the DMP-A6 as UPnP AV, took each one's events and sent them nothing. A run between those two failed two tests on time alone, the Chord's ASIO response at its highest rate (a play's median 64 ms against 50 ms, 16 ms in the other runs) and a DSD64 track modulated to DSD256 over WASAPI (8 underruns); both passed three times in a row alone straight after, and the whole matrix passed in the next run. The AirPlay receiver tests, which play a tone on the receivers, were left out, and so were the zone tests that play on the network players, the HomePods or HQPlayer, or from the NAS, which ran for the zones before (Zones).

On 2026-11-22, before 0.5.1, the 115 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice, on the build of `2104478` in 284 s and on the build of `15f1999` in 272 s; the network-player cases read the Essential Bravo (the KECES), the DMP-A6 and the Chord Poly as UPnP AV, took each one's events and sent them nothing. The AirPlay receiver tests, which play a tone on the receivers, were left out.

On 2026-11-20, before 0.5.0, the 116 hardware tests of the Chord DAVE and the built-in Cirrus codec passed twice on the build of `9a1ba08`; the network-player case read the DMP-A6 as UPnP AV and sent it nothing. The filter also took in the two AirPlay receiver tests added for 0.5.0, which are not part of the matrix: the DMP-A6's test played its quiet tone there for a second in each run, before the owner had been told, and the one for the HomePod pair and the KECES did not find the KECES, which was off. With the KECES switched on by the owner it passed: the HomePod pair and the KECES each paired and played 5 s alone, then both with the DMP-A6 unpaired 8 s in one group, with no error and no receiver leaving.

On 2026-11-15, before 0.4.2, all 98 hardware tests passed twice on the build of `da58f6f`, in 192 seconds each, on the Chord DAVE and the built-in Cirrus codec; the network-player case read the DMP-A6 and the Essential Bravo as UPnP AV and sent them nothing. The commits after it change the network players' stream and the changelog.

On 2026-11-10, before 0.4.1, all 97 hardware tests passed twice on the release build, in 184 and 183 seconds, on the Chord DAVE and the built-in Cirrus codec; the network-player case read the DMP-A6 and the Essential Bravo as UPnP AV and sent them nothing.

On 2026-11-09, before 0.4.0, all 97 hardware tests passed twice on the release candidate, in 196 and 185 seconds, on the Chord DAVE and the built-in Cirrus codec; the network-player case read the DMP-A6 and the Essential Bravo as UPnP AV and sent them nothing.

On 2026-11-08, before 0.3.0, all 97 hardware tests passed twice on the release build, in 184 and 183 seconds, on the Chord DAVE and the built-in Cirrus codec; the network-player case read the DMP-A6 and the Essential Bravo as UPnP AV and sent them nothing.

On 2026-11-05, before 0.2.3, all 97 hardware tests passed twice on the release build, in 200 and 196 seconds.

On 2026-11-03, before 0.2.2, all 97 hardware tests passed twice on the release candidate, in 194 and 189 seconds, and once more in 194 seconds after manual track changes began to keep the device open.

On 2026-11-02, before 0.2.1, all 97 hardware tests passed twice, in 189 and 190 seconds. Before that the WASAPI polling test had failed in 2 of 5 runs right after other tests switched the DAVE to another format: the driver reported room that GetBuffer did not grant yet, which 0.2.1 waits out. Five runs of the output parameter tests in a row then passed.

On 2026-11-01, before 0.2.0, all 97 hardware tests passed again in 195 seconds on the same two devices, as they had on 2026-10-31 before 0.1.0 in 196 seconds: playback on every backend with each FLAC decoder, the other formats, DSD rates and DSD switching, device fallback, the output parameters and the Server's playback path.

The hardware runs of 2026-10-20 and 2026-10-21 played through the Engine and Server APIs on a Chord DAVE (WASAPI, ASIO and Kernel Streaming) and a built-in Cirrus codec (WASAPI and Kernel Streaming).

- 91 hardware cases passed: FLAC playback controls on every backend of both devices, and WAV, ALAC, AAC, MP3, WASAPI shared mode and DSD (native, DoP and DSD to PCM) wherever the device can play them.
- DSD64 to DSD512 played on the DAVE. DSD512 over DoP needs a 1411.2 kHz carrier; where the device does not offer it, the attempt is refused or reported as a driver failure rather than assumed to work.
- Kernel Streaming has no native DSD, because Windows defines no Kernel Streaming DSD format, so it plays DSD as DoP or, when allowed, as PCM.
- The Cirrus codec takes 24-in-32-bit samples up to 192 kHz, a container the DAVE refuses. It has no DSD mode, so it receives DSD only converted to PCM, never DoP or native DSD.
- A separate DAVE run of the output parameters (polling buffer, MMCSS, fixed sample rate, silence after a DoP-to-PCM switch and release after a pause) passed 5/5.

### On the Mac

On 2026-12-28, 32 of the CoreAudio hardware cases passed twice on the code of `45dbc34a`, whose Engine and Output Bridge are the released ones, in 57 s and 59 s, on the DAVE and the built-in speakers, none skipped: the cases of 2026-12-26 below, again with files of digital silence, unmuted.

On 2026-12-26, before 0.7.0, 32 of the CoreAudio hardware cases passed twice on `da7a697`, in 78 s and 79 s, on the DAVE and the built-in speakers: 16 and 24 bits from 44.1 to 384 kHz and DoP to DSD256 on the DAVE, 44.1 to 96 kHz on the built-in output, bit-perfect without an underrun, with conversion, shared mode, gapless, seek, pause and a held device refused. By the owner's wish they played files of digital silence, unmuted, in place of the tones. Two cases were left out, as they move a device's own volume: each device's own volume read, followed and set, and two devices playing at once, each held by its zone. Both had passed on 2026-12-19 (below).

On 2026-12-14, for 0.7.0, the 31 CoreAudio hardware cases (`CoreAudioHardwareTest.cpp`, MAC-R07) passed in one run of 47 s on the owner's MacBook Air M2 with macOS 27.2.1, through the Chord DAVE on USB and the Mac's built-in output, and again with float32 counted as bit-perfect (`8918bf1`). They play tones at -30 dBFS and read back from CoreAudio the format, the nominal rate and the hog owner while each plays:

| Device | Case | Result |
|---|---|---|
| DAVE | 16 and 24 bit at 44.1, 48, 88.2, 96, 176.4, 192, 352.8 and 384 kHz | 24-in-32 in the DAVE's 32-bit integer format, hog mode, bit-perfect |
| DAVE | DSD64, DSD128 and DSD256 | DoP at 176.4, 352.8 and 705.6 kHz, bit-perfect |
| DAVE | Gapless between two tracks, seek, pause and resume | passed |
| Built-in | 16 and 24 bit at 44.1, 48, 88.2 and 96 kHz | float32, hog mode, bit-perfect |
| Built-in | 192 kHz | resampled to 96 kHz, or refused with conversion off |
| Built-in | DSD64 | refused, or PCM with DSD conversion on |
| Built-in | Shared mode | the device's own rate without hog mode, processed |
| Both | Opened exclusively a second time | refused as in use |

The display must be awake: with the lid closed and the display asleep, CoreAudio stopped serving every program after a few seconds, so the run goes under `caffeinate -u -d -i`. After hours of repeated runs the DAVE took no rate change any more, `AudioDeviceStart` failing with 35 at 192 kHz first; with its USB cable plugged in again, all cases passed.

On 2026-12-19 (`4bfa9ba`) the DAVE's USB cable was pulled while `camelcli` played 24-bit 96 kHz to it in exclusive mode. Playback paused with "CoreAudio device disconnected" between two of its readings, 0.2 s apart, and kept its position; plugged in again, the DAVE was listed under the same UID and played at 96 kHz bit-perfect. Pulled once, outside the app and its queue.

The same day two cases were added (`f250c12`), and the 33 hardware cases passed in one run, the two new ones ten times over. Each device's own volume was read, set lower, followed when CoreAudio moved it back, muted and unmuted, and left as it was found. Two zones then played at once, the DAVE at 96 kHz / 24-bit and the built-in output at 44.1 kHz / 16-bit, each holding its device in hog mode, bit-perfect without underruns, while a third zone following the system default onto the built-in output was refused as in use.

## Network players and AirPlay receivers

Checked on 2026-12-13 for 0.6.4, whose network code moved behind the platform headers, from the package of `9bd0f31` on a copy of the demo library, driven through UI Automation, the owner told first. A network player has only Fixed or its own volume, so each was muted on the player from CamelPlayer before it played and put back to its own level afterwards. The Chord Poly over UPnP AV fetched a 44.1/16 FLAC as WAV, its position moving; pause held 0:50, play went on, and Next moved to a 48/24 track it fetched too. One control request and one volume request to it timed out once (12002) while it played, and nothing after it failed. The Poly over AirPlay played the same FLAC for 35 s and paused. The firewall rule for network players was added from Settings › Audio outputs, the owner allowing it in the UAC prompt. The KECES was not played: it reports mute and plays at its full level (2026-11-23). With Show what's playing on Discord on and covers off, the app said Connected to Discord, and the owner saw the track in Discord while it played muted on the default device.

Checked on 2026-11-15 for 0.4.2, from a silent demo copy, the decoder dr_flac: a 65-minute 24-bit 192 kHz FLAC of digital silence, 4.49 GB as WAV, whose header says its sizes are unknown (0xFFFFFFFF), played to each player with its volume set to 5 first. The Essential Bravo and the DMP-A6 played it on, their position moving for 30 s. The Chord Poly asked for the chunk after the data where the header says it ends, at byte 4,294,967,340; CamelPlayer took that for a seek to 62 minutes, and the Poly refused the restarted stream and stopped after 4 s. With such a request answered as the end of the stream (`4fad0a5`) it played on, showing 1:02:08, the length the header gives.

The two HomePod minis, two receivers grouped in CamelPlayer, were checked with the owner listening, on a copy of the owner's library and settings: a receiver turned off in Settings stopped and left the group while the other played on; one added back mid-track joined in step; and with the Home app allowing only people sharing the home, a receiver turned on was refused, then, allowed again, was asked again when turned on and played without a restart. The Home app shows no track for either receiver, so the track a joining receiver is told was seen only on the fake receiver of the tests. While refused, the engine logged "the receiver is in use by another source" rather than the refusal.

Checked on 2026-11-07 and 2026-11-08 for 0.3.0 with the owner at home, in Release builds started from Explorer on a copy of the owner's library and settings, music on a NAS over Wi-Fi. The players:

- **Eversolo DMP-A6**, wired: UPnP AV, no DSD among its 392 protocolInfo entries, so DSD goes to it as DoP in WAV. Over AirPlay (`et=0,1`, `vs=105.1`, `pw=false`) it takes an unencrypted session.
- **Essential Bravo ID E620** (the owner's KECES, a Linkplay MUZO Cobblestone module, firmware `p20.Linkplay.4.6.529755`): UPnP AV. Its AirPlay receiver (`et=0,4`, `vs=366.0`) answers OPTIONS and refuses ANNOUNCE with 403, so it is listed as not supported and stays on UPnP.
- **Chord Mojo 2 with Poly**: UPnP AV, declaring DSF and DSD.
- **HomePod mini stereo pair** (two `AudioAccessory5,1`, `et=0,3,5`, `vs=1005.13.2`, `ov=27.2`, both announcing the pair's name in `gpn`): AirPlay 1 at 44.1 kHz / 16 bits, a session to each speaker.
- **MacBook Air** (macOS 26, `et=0,3,5`): refuses the connection with 403 and is listed as not supported.

Probed again on 2026-11-17 for 0.5.0 (AP2-R08), with a throwaway script outside the repository: mDNS from port 5353, `OPTIONS`, `ANNOUNCE` with a plain ALAC description and its `TEARDOWN`, `GET /info`, and transient pair-setup with PIN 3939 to M4 on one connection. Nothing was played.

| Receiver | Model, `srcvers` | `et` | Plain session (`OPTIONS` / `ANNOUNCE`) | Transient pairing 3939 | Features that matter |
|---|---|---|---|---|---|
| HomePod mini pair (主臥, two speakers) | `AudioAccessory5,1`, 1005.13.2 | 0,3,5 | 200 / 200 | taken (M4 proof) | RAOP, buffered audio, PTP, HomeKit and transient pairing; `acl=0` |
| KECES (Essential Bravo ID E620) | `MUZO Cobblestone`, 366.0 | 0,4 | 200 / 200 (refused with 403 on 2026-11-08) | taken | RAOP, buffered audio, PTP, HomeKit and transient pairing, MFi |
| Chord Poly | `Chord Poly`, AirTunes 105.1 | 0,1 | 200 / 200 | none (400) | AirPlay 1 only, ALAC 16/44.1 stereo, `pw=false`; answers only a query from port 5353, by multicast |
| Eversolo DMP-A6 | `eversolo,1`, 105.1 | 0,1 | 200 / 200 | none (455) | AirPlay 1 only, ALAC 16/44.1 stereo, `pw=false` |
| Sony BRAVIA (客廳的電視) | `Y-50S30`, 377.40.00 | — | 403 / 403 | taken | no `_raop._tcp`: AirPlay 2 only, buffered audio and PTP timing, HomeKit and transient pairing |
| MacBook Air (macOS 26) | `Mac14,2`, 1005.13.5 | 0,3,5 | 403 / 403 with a password; 401 (`Digest realm="airplay"`) without one, for anyone on the network and for everyone | refused at M4 (error 2) | RAOP, buffered audio, PTP, HomeKit and transient pairing |

The TV in standby is not on the network at all: nothing answers mDNS for it, whether asked by multicast or at its address, its ports 7000, 8008 and 80 time out, and Wake-on-LAN to its address (a locally assigned MAC) or to its device ID does not wake it; Roon does not find it either. The Mac with "Allow AirPlay for" set to everyone and no password shows "Allow … to AirPlay?" at `POST /pair-pin-start`; after Allow, the same connection still had 401 for `OPTIONS` and `ANNOUNCE`, transient pairing with 3939 failed at M4 (error 2), and a normal pair-setup M1 answered error 3 (back off). What the Mac takes after that prompt is not known: no code was shown, and the pairing it accepts is not one CamelPlayer has.

Played on 2026-11-18 for 0.5.0 (AP2-R10, AP2-R12, AP2-R14 to AP2-R16), in Release builds started from Explorer with the owner's library and settings, the owner listening. The MacBook Air (macOS 27.2.1, AirTunes 1005.13.5): with its password, transient pairing with the password; with "Require password" on and no password set (it announced 0x204), the code it showed, which left keys that pair-verify then took; without a password, transient pairing with 3939. Each new sender is asked about in a notification, which names CamelPlayer, and the Mac holds the first request for up to 15 s for the answer. Over AirPlay 1 the Mac set up the session and never read its packets, so nothing was heard; over an AirPlay 2 realtime session (ALAC 16/44.1, NTP timing) it played. The Sony BRAVIA (`Y-50S30`, 377.40.00, `_airplay._tcp` only, 0x204) took transient pairing with 3939 and an AirPlay 2 realtime session, and answered 400 to a stream SETUP without `sr`, `streamConnectionID` and `supportsDynamicStreamID` false. Both played a FLAC album from the NAS with pause and play, a seek, the next track and the volume, without a break once sealing a packet took 30 µs instead of 12 ms; the TV and the HomePod pair played together, both without a break.

Over UPnP, each of the three players played FLAC from the NAS with seeks and gapless changes, no gap or noise heard; a DSP change restarted the stream after a short pause; a pause from the player's own remote or app was followed at the same position; another source taking the player stopped CamelPlayer with "in use by another source" while the other source played on. DSD64 went to the DMP-A6 as DoP, shown as DSD64 on the player, to the Poly as native DSF, bit-perfect, and to the Bravo as 176.4 kHz PCM, its setting; all three were heard. The DMP-A6's volume was read and followed (32); the Poly's read 100 and was never written. The Bravo, set to fixed volume by JPLAY, reports volume 100 while playing and 0 with mute while paused or in standby; CamelPlayer showed each as read and wrote none. In its standby the Bravo answers Play and then stays stopped, and CamelPlayer reports "did not start playing" 5 s later. Play after CamelPlayer released a player at 60 s paused went on from the same place.

On 2026-11-19, for 0.5.0, the DMP-A6's occasional "network player volume: HTTP request failed (12152)" was traced, playing to it with the player itself muted. Its server (Platinum 1.0.5.13) answers one request on a connection and leaves the connection open without saying it will close; WinHTTP handed that connection to the next request to the player, even one from another session, and the player closed it on that request unanswered: GetMute, sent right after GetVolume, failed every 15 to 60 seconds. With every request now asking to close its connection, the player played 62 minutes with no such warning in the log.

The HomePod pair played from the NAS with a seek, a pause, a track change, a DSP change, the receiver's own volume and a language change that did not stop the music, both speakers heard and no noise; an iPhone taking it over stopped CamelPlayer with "in use by another source". It then played 2 hours and 3 minutes unbroken, 27 CD-format tracks in order, "bit-perfect to the receiver" throughout and no AirPlay warning, error or resend in the log, and the owner heard the two speakers still in step afterwards. Separated in the Home app, one HomePod alone was found and played. Paired again, the pair came back under a new device ID; on 2026-11-08 the release build found it and moved the saved pair's entry, enabled state and volume (29) to the new ID, recording its two speakers, and the old entry went.

## HQPlayer

Played on 2026-12-13 for 0.6.4 on this computer, from the package of `9bd0f31` on a copy of the demo library, driven through UI Automation: HQPlayer Desktop 6 in its evaluation, its output ASIO to the Chord DAVE, its volume turned from fixed to adjustable for the check and its settings put back afterwards. Found at localhost:4321 and chosen as a zone with HQPlayer's volume, muting from CamelPlayer set HQPlayer to its minimum, -60 dB, as HQPlayer's own Status reported, before anything played. A 44.1/16 FLAC played, the lamp saying Bit-perfect to HQPlayer and HQPlayer reporting the track's 192 s; pause held 0:46, Next started a 6:02 track, and resume and pause again followed HQPlayer's states.

Played on 2026-11-19 for 0.5.0 on this computer, with the owner present: HQPlayer Desktop 6, engine 6.3.3, in its evaluation, which ends after 30 minutes a start, its output ASIO "ASIO Chord 1.05" to the Chord DAVE at fixed volume, from a Release build on a muted copy of the owner's library, driven through UI Automation. A FLAC 44.1/16 album from the NAS, upsampled by HQPlayer to 352.8 kHz, played and moved on by HQPlayer's own track change without a stop; pause, resume, a seek to 1:00 and Next worked, HQPlayer's position matching CamelPlayer's; turning Crossfeed on reloaded the stream at the same place within about 1 s. A DSF DSD64 album from the NAS went to the DAVE as DSD128, HQPlayer's choice, and pause, resume and a seek worked, but each track stopped at its end with "HQPlayer could not open its output": HQPlayer follows a DSF with the next track only when its header points to metadata, and from `7836376` the stream's DSF ends in a tag the header points to, after which the next track played on. Stop in HQPlayer's own window stopped CamelPlayer with "HQPlayer is in use by another source"; a pause while HQPlayer was still starting DSD had been taken for another source's, fixed in `576fc30`. With the DAVE's ASIO held by another program, HQPlayer stopped about 1.5 s after Play, and CamelPlayer, after one more Play, said HQPlayer could not open its output; once the driver was free, Play worked without restarting HQPlayer. The end of the queue stopped as a plain stop. Next pressed 2 s after a DSP change waited about 15 s for HQPlayer, which was still starting the reloaded stream. An HQPlayer on another computer was not checked: the owner left the Mac out.

## In the app

Checked from 2026-12-23 to 26 for 0.7.0 on the Mac, on made-up libraries in data folders of their own with every output muted at -80 dB: every page, menu, dialog and message in English and in Traditional Chinese, the light, dark and black themes and the ten accent colors (MAC-R36). The interface was then reviewed page by page, with more contrast, at the smallest window and by keyboard too, without the `/ui-ux-pro-max:ui-ux-pro-max` skill of earlier releases. Every fault found was fixed. On 2026-12-28 Increase Contrast and then Reduce Motion were switched on in macOS itself, with the packaged app of `45dbc34a` open. With Increase Contrast the window followed at once, and most pages, the queue, Now Playing and five of the seven pages of Settings were looked at in the light theme, and fewer of them in the dark and the black one: the bar, the sidebar, the cards and the fields have clear outlines and the text stands out more. The dialogs were not looked at so. With Reduce Motion the rows of covers and the lyrics go straight to their place. No fault was found. Not checked: VoiceOver (OP-R352). On 2026-12-27 the error bar and the refusal of a computer of another version were seen in both languages, the refusal against stand-ins of an older and a newer version, not a real older CamelPlayer.

Checked on 2026-12-13 for 0.6.4 in its package, through UI Automation on copies of the demo library with every output muted: Mono turned on and off in Settings › DSP processing and in the DSP button's menu, first in both, kept in `settings.json` as one setting for every output, with the signal path listing Mono and DSD's DSP on DSD sources shown on and greyed (OP-R195 to OP-R199); the left and right test file heard by the owner in stereo and in mono. The DSP summary for a chain that needs no preamp (crossfeed, an EQ of one -6 dB cut, Mono, crossfeed with Mono) said the chain needs none in both languages, where 0.6.3 shows "−-0.0 dB" for crossfeed alone (OP-R200). Every page of the navigation, the eight smart playlists, an album's and an artist's page, Now Playing and the queue opened with their content. The library's sort keys were rebuilt under the pinned ICU at the first start, and the orders by title, album and artist, of the tracks and of the albums, were the same as 0.6.3's, in English and in Traditional Chinese, the library sorting by its zh-TW collation in both. The release's interface changes were reviewed with the `/ui-ux-pro-max:ui-ux-pro-max` skill before the release candidate; its four findings, OP-R196 to OP-R199, were fixed.

Checked on 2026-12-06 for 0.6.3 in the release build, driven through UI Automation on a copy of the demo library with every output muted: Now Playing with synced lyrics beside the cover, and without lyrics over the artist's picture read from the artist's folder; the sleep timer started from the play button's menu, its time left shown beside the player bar and cancelled again; Library health, its duplicate tracks and the file check, which found the two damaged files of the demo library. Settings › Library's two switches read Off in English, where 0.6.3's first build showed the Chinese word for it.

Checked on 2026-11-15 for 0.4.2 on a copy of the owner's library and settings, the owner listening on the Chord DAVE: the tracks of 陳綺貞 – 沙發海, which skipped to the next about 10 s before their end, played to their last second, and Previous went back to the track before. Gapless changes, crossfades, EQ changes while playing and the end of a DSD stream sent short were checked by the tests and the hardware matrix only, not by ear.

Checked by hand on 2026-11-10 in Release builds for 0.4.1:

- On the Folders page of a demo library of 17 albums, a double-click on a folder further down the scrolled list: the published 0.4.0 closed with an access violation in the folder click handler, twice in two tries. After the fix, four such double-clicks, one on the album wall and one on Home opened what they clicked, and CamelPlayer stayed open.

Checked by hand on 2026-11-09 in Release builds for 0.4.0:

- On a local library of 13 files of every format copied from the NAS, on the Chord DAVE: the ReplayGain analysis measured every untagged track and made its waveform in the same pass. DSD64 played as native DSD with its waveform made while it played, in about 18 s, and no underrun; a click on the waveform seeked, and the pointer showed the time there. The signal path showed ReplayGain −7.4 dB from the analysis, −4.1 dB from a tag and +13.7 dB, not clipping at a peak of 0.17. With the window set to any time, the rest got their waveforms, DSD128 and DFF included.
- Two FLAC tracks of an album in the owner's library, whose frame count does not match their STREAMINFO, played but got no waveform; the ReplayGain analysis had given up on such files since 0.3.0. Both now keep what was decoded before the end.
- Go to playing in the folder tree, on a generated library of 160 folders and 720 WAV files with every folder open: the 0.4.0 package before the fix stopped eight rows above the playing track. After it, the track was shown from the button, from Ctrl+L at the top of the tree, and with the library folder closed, so that all 160 folders opened again at once.

Checked by hand on 2026-11-07 and 2026-11-08 in Release builds for 0.3.0, on a copy of the owner's library and settings (ASIO on the Chord DAVE, music on a NAS over Wi-Fi):

- The first sound on the DAVE over ASIO from the NAS, warm, with 0%, 50% and 100% of the cores kept busy, from the press to the sound the driver took: the first play 0.21–0.62 s; a change to a track of the same format 0.1–0.6 s, once 1.2 s, to 96 or 192 kHz 0.9–1.4 s, about 450 ms of it reopening the ASIO driver at the new rate, and to DSD64 1.8–2.4 s, the DAVE switching to DSD. A first reading of 1.4–2.2 s for the first play took the time of the engine's log line, written up to a second after the sound. One album's first play still took 1.5–2.0 s: Symphonia read its 3.3 MB embedded cover before the audio, which 0.3.0 now leaves out; on discs of that album not yet read, with the queue panel closed and half the cores busy, the first play took 0.27–0.34 s against 0.31–0.68 s before.
- A DSD256 tone limited to DSD64 on the DAVE showed DSD256 → DSD64, native DSD, processed, in the signal path.
- With "when playing from a folder" on to the end of its library folder, playing a folder from its page and from the tree queued its 16 tracks and then the folders after it, 55,583 entries in all; with it off, the 16 tracks only.
- Go to playing, with 残夢 playing: the album wall went to its card in about a second, the 71,437-track list selected the track in 1.8 s and the closed tree opened down to it in 0.6 s.
- Measuring the load of playback with that 55,583-entry queue found the check of the queue's files reading the whole file table every 5 seconds while a track played, 26 MB each time: the queue position saved every 5 seconds counted as a library change. After the fix, it reads again only when files or library folders change, and once a minute; reads while playing fell from 28 MB to about 2.5 MB per 5 s.
- The first complete scan by 0.3.0 reads every MP3 and every file an earlier version refused again, 3,744 files there: it took 414 s, against about 30 s for an unchanged scan. Closed at 212 s, the next start read them all again in 400 s, as only the end of the scan recorded the version. After the fix, closed at 210 s with 2,008 of the 3,744 done, the next start finished in 228 s.

Checked by hand on 2026-11-05 in the 0.2.3 Release build, on a copy of the owner's library and settings (ASIO on the Chord DAVE, music on a NAS over Wi-Fi):

- FLAC 16/44.1 from the NAS started 326 and 536 ms after the play request and changed gaplessly to the next track. An MP3 with a Xing header started within a second, reading 1.4 MB from the NAS for its 3.9 MB, continued gaplessly into the next track, and a seek to about 70% of that one continued gaplessly into the track after it.
- Measuring the load of playback found the fingerprint pass reading every file row of the library about every 5 seconds while a track played, 43 MB each time: the queue position saved every 5 seconds counted as a library change, and a pass that playback interrupted never counted as done. FLAC playback read 605 MB in a minute at 19.6% of a core. After the fix it read 7.8 MB, its own bit rate, at 5.4% of a core with the window open and 1.7% minimized, with 194 MB of private memory.

Checked by hand on 2026-11-03 in the 0.2.2 Release build, on a copy of the owner's library and settings (ASIO on the Chord DAVE, music on a NAS over Wi-Fi); the owner's own data was not touched:

- Settings › Decoders lists only FLAC, ALAC, WAV and AIFF. Settings saved with minimp3 for MP3, FFmpeg for AAC, dr_wav for ADPCM and 16-bit lossy output played with mpg123, Symphonia and libsndfile, and were saved without the removed choices.
- Files 0.2.1 refused played: MP3s behind stacked ID3 tags (a Mabinogi soundtrack) with mpg123, and an MP4 concert video whose first track is the picture with Symphonia. AAC and ALAC M4A files played with Symphonia, ALAC bit-perfect.
- MP3s from the NAS started 0.6–0.9 s after the play request with mpg123 once the library scan that follows the start had ended, including Chronicle 2nd 01 and Musica 02, whose start had taken 9.4 and 5.2 s in 0.2.1. A seek to about 70% of a track continued gaplessly into the next. Swallow and GAUZE, which Symphonia and dr_mp3 had played wrongly, played with mpg123.
- Changing tracks by hand every 6–8 s, while the playing MP3 was still read from the NAS, first took 1.4–6.7 s: the Server asked the NAS about every queued track and how the chosen file was spelled, and closing and reopening the ASIO driver took about 450 ms. With both fixed, changes took 44–452 ms from the play request.
- Suggestions for broad queries took 37–44 ms; the first query after start, during the startup scan, took 112 ms.

Checked by hand on 2026-11-02 in the 0.2.1 Release build, on the owner's library and settings (ASIO on the Chord DAVE), which were restored afterwards:

- The first scan by 0.2.1 read again, once, the audio files earlier versions had refused, and the ADPCM WAV files among them became tracks.
- A DTS-CD album (DTS-ES 6.1 in WAV) played through the chosen WAV decoder and FFmpeg's DTS decoder, downmixed from 7 to 2 channels and shown as processed. With conversion switched off, every track was skipped as a format the device cannot play bit-perfectly.
- A 16-bit 64 kHz FLAC that the DAVE's ASIO driver accepts but cannot start played at 96 kHz after the failed start, shown as resampled; without conversion it was reported unsupported.
- IMA ADPCM WAV files played with conversion off as a lossy source, padded from 16 to 32 bits without dither, with libsndfile, FFmpeg and dr_wav in turn.

Checked by hand on 2026-11-01 in a Release build, for 0.2.0:

- On the Chord DAVE, with ReplayGain, the parametric EQ, software volume, a 3-second crossfade and TPDF dither to 24 bits all on, the signal path listed every stage: ReplayGain −8.9 dB, the EQ, volume −6.0 dB, the crossfade and the dither.
- Skipping to the next track crossfaded into it without reopening the device.
- A DSD256 file played as native DSD showed Bit-perfect with nothing changing the signal, and noted that native DSD bypasses the DSP.
- With Discord Rich Presence and its cover on, the owner's Discord profile showed the playing title, artists, album, progress and the Bit-perfect state over the file's own cover, served through the cloudflared tunnel; the friends list showed the title, and pausing cleared the activity. cloudflared was downloaded on first use, checked against its pinned SHA-256 before it ran, and ended with CamelPlayer.

## Library performance

Measured on 2026-10-31 in Release on a copy of the owner's 70,715-track NAS library, with measurements on (`CAMELPLAYER_MEASURE`):

- A warm start showed the main window 1.22–1.25 s after the process started and Home's content after 1.9–2.1 s (target: an interactive main window within 2 seconds). The first start after the copy took 2.9 s, as it also upgraded the library database.
- After fast album-wall scrolling and 30 idle seconds the process used 282 MB of private memory (317 MB working set; target: 500 MB or less).
- During fast album-wall scrolling the frame clock ran at about 32 frames a second on that machine (median 31 ms between frames). Most two-second windows had no frame over 46 ms; a few had one frame of 106–226 ms while covers loaded.
- The owner's 157 plays from the NAS on 2026-10-30 and 2026-10-31 started sound a median 0.53 s after the play request, 90% within 0.98 s and the slowest after 3.0 s (target: 1 second from a NAS). Start-up from local files was not measured again.
- The 100k-track first scan below was not repeated, for lack of free disk space for the synthetic files.

Measured on 2026-10-24 after the scan speed-up, in Release with caches not flushed:

- The first page of a grouped search over 100k tracks: p95 79.5–85.4 ms, with the cache warm.
- A first scan of 100k synthetic tracks on a local SSD: 364 s (target: 15 minutes or less).
- A read-only full scan of an 86,684-file NAS share (75,507 tracks): 27.1 minutes; unchanged rescans took 19–20 seconds. NAS scan time is recorded rather than targeted.

The run before the speed-up, earlier the same day, measured a 100k-track search first page at p95 85.4 ms and one- and two-character fallback searches at p95 1,146 and 939 ms. Its synthetic first scan took 897.3 s, with the first 500-file batch at 633.3 s; the same NAS share took 10,507 s to scan fully (147 diagnostics) and 192.7 s to rescan unchanged (no updates, 4 diagnostics). Fingerprinting then hashed whole files: a run over that share was stopped after 157 of 86,680 files (3.21 GB) in 438 s, a rate that projected about 109 hours for its 2.87 TB, and the local index passed the SQLite integrity check afterwards. Fingerprints have since been sampled from the first and last 64 KiB of each file.

## NAS

On 2026-11-22, for 0.5.1, the release package played from the NAS on the Chord DAVE over ASIO, over the 100 Mbps wire, on a copy of the owner's library at schema 23, settings and cover cache, so that the start upgraded it and kept `library.db.v23.bak`, the volume in software at -80 dB and muted and DSD converted to PCM so that the mute held. The first startup scan read the 86,541 files in 370.0 s and was complete; the next starts' scans took 75.6 to 82.7 s. No underrun was logged. The tracks were played once before the measured start, as on 0.5.0's own run on the same copy at schema 23 and the same tracks, measured the same way for comparison, with the CPU as a share of one core:

| Span | Seconds | 0.5.1 read (MB) | 0.5.1 network (MB) | 0.5.1 CPU | 0.5.0 read (MB) | 0.5.0 network (MB) | 0.5.0 CPU |
|---|---|---|---|---|---|---|---|
| Idle after the scan | 30 | 32.3 | 0.0 | 0.5% | 32.2 | 0.0 | 0.6% |
| A FLAC 16/44.1 track (30.5 MB) | 90 | 104.8 | 86.5 | 2.4% | 47.5 | 26.8 | 1.7% |
| A DSD64 track to PCM (233 MB) | 90 | 154.6 | 127.1 | 3.8% | 137.5 | 107.8 | 3.2% |
| An MP3 track (9.2 MB) | 90 | 70.4 | 54.0 | 2.6% | 70.6 | 54.3 | 3.0% |

Both versions also made waveforms for six other tracks during their runs, reading those files whole from the NAS, and took different ones: what each span read beyond its own track depends on which fell into it. The first measured start of each version also made the day's library backup in its idle span, 556 to 561 MB of local reads; it is made once a day.

On 2026-11-20, for 0.5.0, the release package played from the NAS on the Chord DAVE over ASIO, over the 100 Mbps wire, on a copy of the owner's library at schema 22 and settings, so that the start upgraded it and kept `library.db.v22.bak`, the volume in software at -80 dB and muted and DSD converted to PCM so that the mute held. The first startup scan read the 86,578 files in 402.7 s and was complete; the next start's scan took 98.3 s. No underrun was logged. Measured on that next start, with the CPU as a share of one core:

| Span | Seconds | Read (MB) | Network (MB) | CPU |
|---|---|---|---|---|
| Idle after the scan | 30 | 1.0 | 0.0 | 0.0% |
| A FLAC 16/44.1 track | 90 | 13.5 | 10.5 | 0.8% |
| A DSD64 track, to PCM | 90 | 103.3 | 103.2 | 4.4% |
| An MP3 track | 90 | 6.9 | 3.8 | 0.7% |

On 2026-11-15, for 0.4.2, the release build played from the NAS on the Chord DAVE over ASIO, on a copy of the owner's library and settings at schema 21, so that the start upgraded it, the volume in software at -80 dB and muted and DSD converted to PCM so that the mute held. The first startup scan of the 86,578 files read every MP3 again and took 690 s; a fingerprint the album wall's covers had put off made the scan incomplete, and a second full scan of 268 s followed at once. The next start's scan took 115 s and was complete. No underrun was logged. Measured on that next start, with the CPU as a share of one core:

| Span | Seconds | Read (MB) | Network (MB) | CPU |
|---|---|---|---|---|
| Idle after the scan | 34 | 1.1 | 0.0 | 0.1% |
| A FLAC 16/44.1 track | 93 | 179.0 | 70.2 | 81.1% |
| A DSD64 track, to PCM | 88 | 172.5 | 131.3 | 17.4% |
| An MP3 track | 69 | 60.8 | 16.2 | 9.7% |

The FLAC track kept about one core busy for its first 70 s, in WinUI's composition thread, and then 1–5%; played again, and another FLAC played for the first time, it took 48% for 10 s and about 1% after, so the 70 s were not seen again.

On 2026-11-19 the cause was found on the same copy of the library, over the 100 Mbps wire: the waveform's fade-in, a XAML OpacityTransition, kept the composition thread drawing every frame for 5–65 s after 8 of 10 track starts, a whole core each time, and for none with the waveform turned off or the fade taken out. The fade now runs as a storyboard: after 10 track starts no thread stayed above half a core past the first 5 s, and three FLAC tracks from the NAS took 3.1–4.6% of one core over 90 s each, reading 38–43 MB.

On 2026-11-19, for 0.5.0, the NAS was cut off by unplugging its network cable while Settings › Rebuild library reread the same copy of the library over the 100 Mbps wire and a FLAC track played from it. Windows' SMB client rode out cuts of 62 s and 37 s: reads waited and none failed, and playback went silent with the play button still showing playing until the NAS answered, then went on by itself; meanwhile the engine logged an underrun line every 60 ms, 1,218 lines, now at most one a second. A cut of 3 min 41 s failed the reads: playback paused with "Source unavailable", and Play went on from where it had stopped once the NAS was back; the rebuild ended incomplete after 28,586 files with 2,399 warnings for the files and folders it could not reach, marked the share offline and scanned it again 42 s after the NAS answered. The complete scan after it found all 86,578 files: none marked missing, the 71,467 tracks and 4,761 albums as before, and the plays only added to.

On 2026-11-09, for 0.4.0, the release candidate played from the NAS on the Chord DAVE over ASIO, on a copy of the owner's library and settings with the library still at schema 20, so that the start upgraded it. The first startup scan of the 86,565 files took 593 s, as the first complete scan of a new version reads every MP3 and every file an earlier version refused again; the next start's scan took 113 s, at the Low scan speed. No underrun was logged, and the FLAC played bit-perfect with its waveform shown. Measured on the process, with the CPU as a share of one core:

| Span | Seconds | Read (MB) | Network (MB) | CPU |
|---|---|---|---|---|
| Idle after the scan | 34 | 54.9 | 11.9 | 48.3% |
| A FLAC 16/44.1 track | 93 | 167.5 | 80.4 | 32.7% |
| A DSD64 track | 88 | 320.4 | 168.8 | 30.5% |
| An MP3 track | 69 | 82.8 | 29.2 | 19.6% |

On 2026-11-05, for 0.2.3, a track played from the NAS on the Chord DAVE over ASIO while Settings › Rebuild library reread a copy of the owner's 86,479-file library from it. No underrun occurred, and the median start, seek, track change, pause, play, queue, settings, album wall and search suggestion took 47, 1,199, 836, 467, 15, 15, 5, 20 and 47 ms, against 63, 1,220, 885, 464, 15, 15, 12, 27 and 51 ms with the library idle. The rebuild read 1,201 files in 162 s while playing. The share answered slowly that night: the app's startup scan took 374.5 s at 00:45 and 28–63 s after 06:30, against 32–33 s on 2026-11-03.

A Release run on a real SMB share on 2026-10-23 and 2026-10-24 passed:

- full and unchanged incremental scans of representative FLAC and DSD folders;
- 2,000 change events, with a zero-byte notification-overflow signal;
- recursive rename and delete detection;
- a temporary folder becoming unavailable and reconnecting, without losing records.

## Zones

Checked on 2026-11-23 for 0.6.0 on the owner's devices, with the owner's word, from Release builds of the zone work, the hardware tests (`ZoneHardware.*`) committed as `1463e3c`. Every zone played a quiet tone at -50 dBFS, the DSD ones made by a sigma-delta modulator at -50 dB, and the network players' tracks were copies in the NAS's test folder, read over the wired link.

- **Six zones at once for 30.1 minutes**:
  - The zones: the Chord DAVE through ASIO (a DSD64 tone played natively, then a FLAC tone), the built-in Cirrus through WASAPI exclusive, the Eversolo DMP-A6, the KECES and the Chord Poly as UPnP AV players from the NAS, and the bedroom's HomePod pair over AirPlay, each queue repeating.
  - Every zone played within 4.7 s. In turn each was paused, played again, sought to 60 s and moved on, while the others played on.
  - CPU averaged 5.0% of one processor and peaked at 30%; private memory peaked at 177 MB.
  - The DAVE, the Cirrus, the Poly and the HomePods played the whole run with no underrun, stall or error.
  - **The KECES** stopped about 13 minutes in, 27 s into a track, saying "the player is in use by another source". Its turn played it on; 27 s into its next track it stopped the same way and stayed paused to the end. Alone, and in a 3-minute rerun of the six zones, it played on.
  - **The DMP-A6** stood still 18 times, its position at 98.6 s for the last 80 s. A 3-minute rerun with the log on showed its zone's stream reopened every 3.2 s, 7 s further on each time, while it played the 96 kHz/24-bit tone beside the others. Alone, playing a 44.1/16 tone, it opened once.
- **HQPlayer against the DAVE's own zone**: HQPlayer 6 Desktop, evaluation, set to the DAVE through its ASIO driver.
  - HQPlayer first: the DAVE's zone was refused as in use ("the device took 17 formats and could start none: another program may be using it"), and HQPlayer played on.
  - The other order could not run as meant: HQPlayer kept the driver for a while after it stopped. The DAVE's zone then failed with "96000 Hz / 24-bit / 2 ch has no bit-perfect format on this device", where it should have said the device is in use. A few minutes later the DAVE played again.
- **The DAVE's ASIO driver beside FlexASIO on the Cirrus**: both played for 10 s with no underrun, each with callbacks of its own, and the DAVE's WASAPI and Kernel Streaming zones were refused as in use.
- **Three DSD256 zones from the NAS**, 90-second tones started 20 s apart: the DAVE natively, the DMP-A6 and the KECES as DoP at 705.6 kHz (the test meant the KECES to take PCM but left its output on native DSD).
  - The DAVE played 70 s with no break or underrun, and the KECES played on.
  - The DMP-A6 stood still once, in a one-second check at 51 s.
- **Two zones modulating PCM to DSD256 at once**:
  - The DAVE modulated a 96 kHz tone to native DSD256 with the seventh-order modulator, with no underrun, at 114% of one processor on average and 176% at the peak.
  - The DMP-A6 was sent DSD256 as DoP at 705.6 kHz. It fetched the stream four times and never played, and its zone ended stopped with no error.
  - No other output here takes DSD256, so the pair could not run, and the notice for a computer that cannot keep up was not seen on hardware. A test that holds the DSP stage back checks it.

Run again the same day once those faults were fixed, from the build of `f56ffd2`:

- **Six zones at once for 30.1 minutes**: every zone, the KECES and the Poly included, played the whole run with no underrun, stall or error while each was paused, played again, sought to 60 s and moved on in turn. CPU averaged 7.4% of one processor and peaked at 45%; private memory peaked at 185 MB. No seek was taken from following a player.
- **The KECES** had fetched each track a second time some 12 s in, now and then from its start, and then stopped once it had played what it held: the stream had stood still after the 30 s it took before it played. Kept that far ahead, it fetched nothing twice. After the owner power-cycled it, it started twelve times in a row within 2.6 to 2.8 s, where it had twice waited 20 s in TRANSITIONING without asking for the stream.
- **The DMP-A6**'s reopened stream was its own fault. A Python script serving a WAV file, with no CamelPlayer in it, showed it running through every 24-bit or high-rate WAV at 2 to 10 times real time and stopping at the track's length, while 44.1/16 played in real time. Reset by the owner (it came back under a new UDN), it played 96 and 192 kHz/24 and DoP DSD256 in real time, as did the KECES and the Poly. A zone whose player runs ahead of the clock like that is now stopped with a message that says so.
- **HQPlayer against the DAVE's own zone**: HQPlayer first, the DAVE's zone was refused as in use. The other way round, HQPlayer, stopped, kept the DAVE's ASIO driver for as long as it ran, over five minutes, and the DAVE's zone was refused as in use ("the ASIO driver takes no format: another program may be using it"); once HQPlayer quit, the DAVE's ASIO zone played at once.
- **Three DSD256 zones from the NAS**, started 20 s apart: the DAVE natively, the DMP-A6 as DoP at 705.6 kHz and the KECES as 176.4 kHz PCM; none broke up and none stood still.
- **Two zones modulating PCM to DSD256 at once**: the DAVE natively and the DMP-A6 as DoP, 60 s, with no underrun on either, at 83% of one processor on average and 155% at the peak; this computer kept up, so the notice was not needed.

The KECES declares only WAV, with no rate, and its coaxial and optical outputs carry PCM to 192 kHz and DSD64 at most: in the first DSD256 run it was sent DoP at 705.6 kHz. As with a USB DAC, CamelPlayer sets no limit of its own for such a player: its highest PCM rate and its DSD output (DSF, DoP or Convert to PCM) are set in its gear from its specification, the KECES's to Convert to PCM.

## Two copies on one computer

Checked on 2026-12-13 for 0.6.4: the packaged 0.6.4 as a Control point, with a data folder of its own, paired without a code with the packaged 0.6.3 as a Server on this computer. Its Mono switch showed and turned on and stayed on, while the 0.6.3 Server kept no `mono` in its settings and its signal path, as a track played, listed no Mono step, as the changelog says.

Checked on 2026-11-25 for 0.6.0 by UI Automation, two copies side by side on this computer, each with its own data folder (`CAMELPLAYER_DATA`), from the build of `0d4135f` and, from the Server stopped and back on, of `0e8ea97`. The Server copy ran from a program folder staged as the release package is, on a copy of the demo data named Living room, its two zones the Chord DAVE through ASIO and the built-in Cirrus speakers through WASAPI exclusive, both muted at −80 dB. The Control point copy started from an empty data folder whose own output was a device that does not exist, muted. A fake GitHub on 127.0.0.1 (`CAMELPLAYER_UPDATE_URL`) offered a 0.5.2 made of the same build.

- **The guide and pairing**: the Control point's guide chose Control another CamelPlayer, which listed Living room · 192.168.0.36:9440 found through mDNS. The address was typed instead, the computer named Study PC, and Pair and connect claimed the Server with no code, as it had no owner. Restarted to control it, the window read CamelPlayer on Living room, with the Server's 17 albums and its queue paused where it was.
- **Two zones**: Play on the Control point started the DAVE's zone. Following the Cirrus zone from its zone picker and playing an album there started the second; both windows showed both playing, muted.
- **Transfer**: Transfer to the DAVE's zone, from the queue's menu, asked to replace that zone's queue. Replaced, the album went on there from 1:08, the Cirrus zone stopped and the Control point followed the queue.
- **Settings**: Play on to the end of its library folder, turned on from the Control point, showed on the Server's Settings page and in its settings.json.
- **Uploads**: an impulse response chosen on the Control point through its Open dialog was kept in the Server's uploads folder and turned on for the DAVE's zone, both windows describing it alike: stereo, 9871 samples at 96 kHz, converted from 48 kHz.
- **The Server stopped and back**: killed, the Server was said not to answer, with Play music on this computer and Control another CamelPlayer offered; started again, it was connected to within 6 s. The player bar then kept the track, time and state from before the kill and followed neither Play nor Next on the Server, while the zone picker was right: OP-R65, fixed as `0e8ea97`. Run again with the fix, the bar showed the queue paused as the Server had restored it, then Play and Next pressed on the Server at once.
- **An update through the fake release server**: Update CamelPlayer on that computer asked to update Living room to 0.5.2, naming the DAVE's zone as playing. Confirmed, the Server downloaded the zip and its sums, checked them, handed them to its updater and exited within 6 s; the updater installed them and started it again 11 s after the confirmation, its queue paused, and the Control point connected again.
  - As the zip's CamelPlayer still said 0.5.1, it never told the updater it had started: once it was ended, the updater undid the update, as for a version that does not start, and the Server came back saying the update to 0.5.2 failed and was undone.
  - With the six bytes of the zip's CamelPlayer.exe that hold its version changed to 0.5.2, its manifest and sums made again, a second update ran through: the Server started again 11 s after the confirmation, the updater reporting 0.5.2 installed, removing its backup and ending, the Server showing Updated to CamelPlayer 0.5.2 with its queue paused, and the Control point connected again showing the same.
- **The Control point playing on its own computer again**: Play music on this computer restarted it as CamelPlayer, with its own empty library and its own muted output.
- **The two swapped**: letting other computers control it served it at 192.168.0.36:9441, the Server copy holding 9440; it asked once whether to start with Windows, answered Not now, and the firewall rule was already there. A third client, `camelcli load`, claimed it first, so that it had an owner. Living room's zone picker then offered Control CamelPlayer on DESKTOP-SNI9J8G, which went to its restart question with no code asked; restarted, it read CamelPlayer on DESKTOP-SNI9J8G, and the other's paired devices listed Load 1 and Living room, connected now.
  - That list said Living room "follows" a zone with no name: the zone of an output whose device is missing, which the zone picker calls Not connected (WASAPI). OP-R66.

## Two computers

Checked from 2026-12-24 to 26 for 0.7.0 between the owner's Windows 10 PC and the MacBook Air on the same network, each controlling the other, with data folders of their own and the zones muted: pairing without a code, with a right and with a wrong one; playing every format, queues, playlists, the library, zones, groups, transfer, DSP and the settings; real AirPlay receivers; both languages, also a different one on each computer; the app ended, the network cut and the computer asleep while playing, after which every link came back by itself (MAC-R35). Updates were then run both ways through local stand-ins for the release feed, of the Control point, of the Server from the Control point, and with only one side updated (MAC-R37). Every fault found was fixed and run again, on packages made before the release's. Not run: a group of two outputs of the Windows PC controlled from the Mac, a CoreAudio device's own volume, and a sleep while playing to a network player, an AirPlay receiver or HQPlayer (OP-R317).

Checked on 2026-11-25 for 0.6.0 between this computer and a second Windows 11 PC on the same wired network, by UI Automation on both (the second PC's through a temporary task in its signed-in session, started over SSH). This computer ran a copy of the build staged as the release package is, on a copy of the demo data named Living room, letting other computers control it, its two zones the built-in speakers and the monitor's audio through WASAPI, muted at −80 dB; a fake GitHub on 127.0.0.1 (`CAMELPLAYER_UPDATE_URL`) offered a 0.5.2 made of the same build. The second PC ran the same build from a folder of its own with an empty data folder, its own output the Windows default device, muted.

- **The guide and pairing**: the second PC's guide chose Control another CamelPlayer, which listed Living room · 192.168.0.36:9440, found through mDNS. Named 書房, it claimed the Server with no code, restarted and read CamelPlayer on Living room with the Server's 17 albums and its queue paused where it was.
- **A second Control point by code**: a second copy on this computer, from an empty data folder, asked for a code; the one Living room showed under Settings › This computer and others paired it as 客廳筆電, and the Server listed both devices connected, each with the zone it follows.
- **Browsing and two zones**: from the second PC, the album wall, an album page, then one album played on the speakers' zone and another on the monitor's zone, followed from the zone picker; both played at once, muted.
- **Both at once**: the speakers' zone paused from the Server's own window showed paused on the second PC within the next snapshot; played again from the second PC, it played on the Server.
- **The Server's window in the notification area** (OP-R116): closed while the second PC played the zone that window followed, the Server went to the notification area and the music played on; Next from the second PC went to the next track.
- **The Server asleep and back**: this computer put to sleep while the second PC played; the zone's device went away as it slept and the zone stopped with "device disconnected". Woken by the power button after 11 s, the second PC said the Server did not answer 10 s after the wake and was connected again 2 s later; Play went on from 3:16.
- **Updating the Server**: Update CamelPlayer on that computer asked to update Living room to 0.5.2, naming the two zones playing and 客廳筆電 as connected. Confirmed at 20:15:56, the Server downloaded the release, its updater installed it and the Server was running again at 20:16:08, showing Updated to CamelPlayer 0.5.2; both Control points connected again by themselves, their queues paused.
- **The second PC playing on its own again**: Play music on this computer restarted it as CamelPlayer, with its own empty library and its own muted output.
- **The two swapped**: letting other computers control the second PC served it at 192.168.0.7:9440. Its question about Windows' firewall was cancelled, a rule for its program already letting private networks in, and the one about starting with Windows answered Not now. Living room's zone picker then listed Control CamelPlayer on DESKTOP-Q1SOL3T under Other CamelPlayers, which went to its restart question with no code asked, naming 客廳筆電 as to be cut off; restarted, this computer read CamelPlayer on DESKTOP-Q1SOL3T, added the second PC's music folder through the Server's folder browser (2 albums, 10 tracks) and played one there, the second PC showing Living room playing other music in that zone.
- **Covers on the first connection** (OP-R110): after the guide's restart the player bar showed no cover now and then, and once a Home tile did not either. Fixed, four restarts of the second PC with no cover cache showed every cover.

## Known limits

- An update from 0.4.1 runs 0.4.1's updater, which deletes every file and folder beside CamelPlayer; from 0.4.2 on, updates touch only the program's own files.
- Up to 0.6.4, a FLAC whose every frame is two CONSTANT subframes of silence does not open, as the 4 GB stream check's file. 0.7.0's own decoder reads such a file whole, with the right MD5 (20 s of silence, on the Mac, 2026-12-27).
- The owner's NAS sends no change notification at all for a write that keeps a file's size, as a tag edited in its padding (a write that renames or resizes a file is notified). Once a scan finds such an edit, CamelPlayer scans that share every 30 minutes instead of every 6 hours and keeps doing so after a restart, so an edit in place is read within about half an hour; Scan now and Scan this folder read it at once (2026-11-18).
- Playback from a share that stops answering for up to about a minute stays shown as playing, silent, until the share answers and it goes on by itself; a longer cut pauses it with "Source unavailable".
- A slow link to the NAS holds DSD256 back: it needs 2.82 MB/s, and over this computer's Wi-Fi the NAS once gave 0.7–2.3 MB/s, so a DSD256 file is buffered before it plays (2.4 GHz Wi-Fi later gave 7.7–9.1 MB/s). Over a 100 Mbps wire the NAS gives 11.0 MB/s, and DSD256 from it plays natively on the DAVE with no underrun and no wait (2026-11-18).
- On 2026-11-19, at night, with the output Windows' default device, which was the LG monitor's Intel display audio with the monitor probably asleep, playback raced through four FLAC tracks in 11 s, underrunning thousands of times a second. Whether such an endpoint's clock runs free is not known yet.
