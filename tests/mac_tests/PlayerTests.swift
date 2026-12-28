// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import XCTest

@MainActor
final class PlayerTests: XCTestCase {
    private let words = Words(language: "en")

    private func playing(_ format: camel.audio.AudioFormat = .Flac, rate: UInt32 = 44100, bits: UInt32 = 16,
                         to type: camel.audio.SampleType = .Int24) -> Server.Snapshot {
        var snapshot = Server.Snapshot()
        snapshot.playback.state = .Playing
        snapshot.playback.backend = .CoreAudio
        snapshot.playback.outputMode = "CoreAudio exclusive · hog"
        var source = camel.audio.SourceInfo(), output = camel.audio.DeviceFormat()
        (source.sampleRate, source.channels, source.bitsPerSample) = (rate, 2, bits)
        (output.sampleRate, output.type) = (rate, type)
        snapshot.playback.source = .init(source)
        snapshot.playback.output = .init(output)
        snapshot.playback.format = .init(format)
        snapshot.playback.plan = .init(camel.audio.OutputPlan())
        return snapshot
    }

    private func path(_ snapshot: Server.Snapshot, _ edit: (inout camel.audio.OutputPlan) -> Void = { _ in }) -> SignalPath? {
        var snapshot = snapshot, plan = camel.audio.OutputPlan()
        edit(&plan)
        snapshot.playback.plan = .init(plan)
        return SignalPath(snapshot, words)
    }

    func testTheSignalPathOfAnUntouchedTrack() throws {
        XCTAssertNil(SignalPath(Server.Snapshot(), words))
        let found = try XCTUnwrap(path(playing()))
        XCTAssertEqual(found.verdict, "Bit-perfect")
        XCTAssertEqual(found.route, "FLAC 16-bit → CoreAudio exclusive · hog · 44.1 kHz / 24")
        XCTAssertEqual(found.steps.map(\.state), Array(repeating: .bitPerfect, count: 4))
        XCTAssertFalse(found.steps.contains { $0.stage == .processing })
        XCTAssertEqual(found.steps[2].detail, "16→24-bit")
    }

    func testAnOutputsModeIsInTheWindowsLanguage() {
        let chinese = Words(language: "zh-Hant")
        XCTAssertEqual(SignalPath.mode("CoreAudio exclusive · hog", chinese), "CoreAudio 獨佔 · hog")
        XCTAssertEqual(SignalPath.mode("WASAPI shared · event", chinese), "WASAPI 共用 · 事件驅動")
        XCTAssertEqual(SignalPath.mode("WaveRT polling · native DSD", chinese), "WaveRT 輪詢 · 原生 DSD")
        XCTAssertEqual(SignalPath.mode("WASAPI exclusive · polling", Words(language: "en")), "WASAPI exclusive · polling")
    }

    func testTheSignalPathSaysWhatIsChanged() throws {
        let turned = try XCTUnwrap(path(playing()) { ($0.volumeDb, $0.state) = (-12, .Processed) })
        XCTAssertEqual(turned.steps.filter { $0.state == .processed }.map(\.detail), ["-12.0 dB", "24-bit", "CoreAudio exclusive · hog · 44.1 kHz / 24"])
        XCTAssertTrue(turned.dsp)

        let lossy = try XCTUnwrap(path(playing(.Mp3)) { $0.state = .LossySource })
        XCTAssertEqual(lossy.state, .lossy)
        XCTAssertFalse(lossy.lossy, "the verdict says it")
        let both = try XCTUnwrap(path(playing(.Mp3)) { ($0.volumeDb, $0.state) = (-12, .Processed) })
        XCTAssertTrue(both.lossy)

        let dop = try XCTUnwrap(path(playing(.Dsd, rate: 352_800, bits: 1)) { $0.dsd = .Dop })
        XCTAssertTrue(dop.bypass.hasPrefix("DoP · "))
        XCTAssertEqual(dop.steps[0].detail, "DSD64 · 2.8224 MHz · 2 ch")
        XCTAssertEqual(dop.note, dop.bypassTip)
    }

    func testAnErrorsLineStaysClosedUntilThereIsANewOne() {
        let alerts = Alerts()
        var snapshot = playing()
        alerts.take(snapshot, words)
        XCTAssertNil(alerts.error)

        snapshot.playback.error = .init(camel.audio.ErrorCode.DeviceInUse)
        snapshot.playback.errorDetail = "code 1"
        snapshot.playback.revision = 1
        alerts.take(snapshot, words)
        XCTAssertEqual(alerts.error, .init(title: words("Error_DeviceInUse")))
        XCTAssertEqual(Alerts.Bar(words, .DriverError, "code 1", .CoreAudio), .init(title: words("Error_DriverError"), message: words("Reason_other")))
        alerts.error = nil
        alerts.take(snapshot, words)
        XCTAssertNil(alerts.error)

        snapshot.playback.revision = 2
        snapshot.settings.backend = .HQPlayer
        alerts.take(snapshot, words)
        XCTAssertEqual(alerts.error, .init(title: words("Error_HQPlayerInUse")))
        snapshot.playback.error = .init()
        snapshot.playback.revision = 3
        alerts.take(snapshot, words)
        XCTAssertNil(alerts.error)
    }

    func testOnlyTheWindowThatAskedTellsOfAFolderNotAdded() {
        for words in [words, Words(language: "zh-Hant")] {
            let asked = Alerts(), other = Alerts()
            var command = Server.Command(), snapshot = Server.Snapshot()
            (command.kind, command.path) = (.AddLibraryRoot, "/Volumes/Gone")
            asked.submitted(5, command)
            snapshot.finished.command = 5
            snapshot.finished.failure = .init(Server.Failure(code: .FileOpen, detail: "cannot access library path: /Volumes/Gone", zone: ""))
            for alerts in [asked, other] { alerts.take(snapshot, words) }
            XCTAssertEqual(asked.error, .init(title: words("ServerFolder_NotAdded"), message: words("ServerFolder_Unreadable", "/Volumes/Gone")))
            XCTAssertNil(other.error)
        }
    }

    func testOnlyTheWindowThatAskedTellsOfACommandRefused() {
        for words in [words, Words(language: "zh-Hant")] {
            let asked = Alerts(), other = Alerts()
            var command = Server.Command(), snapshot = Server.Snapshot(), zone = Server.ZoneSnapshot()
            command.kind = .Play
            (zone.id, zone.name) = ("wasapi:dave", "Dave")
            snapshot.zones.push_back(zone)
            func refuse(_ id: UInt64, by holder: std.string) {
                asked.submitted(id, command)
                snapshot.command.id = id
                snapshot.commandError = .init(Server.Failure(code: .DeviceInUse, detail: "", zone: holder))
                for alerts in [asked, other] { alerts.take(snapshot, words) }
            }
            refuse(5, by: "")
            XCTAssertEqual(asked.error?.title, words.error(.DeviceInUse))
            refuse(6, by: "wasapi:dave")
            XCTAssertEqual(asked.error?.title, words("Zone_InUseBy", "Dave"))
            XCTAssertNil(other.error)
        }
    }

    func testWhatFailedAndWhatWasAdjustedIsSaidInTheWindowsLanguage() {
        let chinese = Words(language: "zh-Hant")
        for reason in ["network", "answer", "download", "write", "read", "copy", "differs", "notEmpty", "choice", "lost", "other"] {
            for words in [words, chinese] { XCTAssertNotEqual(words("Reason_" + reason), "Reason_" + reason) }
        }
        XCTAssertEqual(chinese.why(ServerFault.other("HTTP 503", why: "Reason_answer")), chinese("Reason_answer"))
        XCTAssertEqual(chinese.why(ServerFault.other("HTTP 503")), chinese("Reason_other"))
        XCTAssertEqual(chinese.why(ServerFault.changed), chinese("Reason_other"))
        XCTAssertEqual(chinese.unpaired("HomePod", .init(code: .AccessDenied, detail: "not the receiver's", zone: "")), chinese("AirPlay_PairWrong"))
        XCTAssertEqual(chinese.unpaired("HomePod", .init(code: .DriverError, detail: "the receiver did not pair", zone: "")),
                       "HomePod 未能配對：" + chinese("Reason_other"))
        XCTAssertEqual(chinese.unpaired("HomePod", .init(code: .DeviceNotFound, detail: "timed out", zone: "")),
                       "HomePod 未能配對：" + chinese("Error_DeviceNotFound"))

        XCTAssertEqual(chinese.adjusted("Fixed sample rate: requested 96000 Hz, using 44100 Hz (the device refused it)"),
                       "取樣率：設定 96000 Hz，實際使用 44100 Hz")
        XCTAssertEqual(chinese.adjusted("MMCSS task: requested Pro Audio, using none (Windows refused it)"),
                       "MMCSS 任務：設定 Pro Audio，實際使用 停用")
        XCTAssertEqual(chinese.adjusted("this player cannot follow one track with the next without a gap"), "這台播放器無法無縫銜接下一首")
        for setting in ["Upsampling", "DSD upsampling", "WASAPI period", "WASAPI polling buffer", "ASIO buffer", "ASIO output channels",
                        "KS WaveRT buffer", "MMCSS priority"] {
            for words in [words, chinese] {
                let said = words.adjusted(std.string(setting + ": requested 1, using 2"))
                XCTAssertFalse(said.contains("requested") || said.contains("_"), said)
            }
        }
    }

    func testAReceiversQuestionIsShownWhileItIsAsked() {
        let alerts = Alerts()
        var playback = Server.PlaybackSnapshot()
        playback.receiverAsking = "Kitchen"
        alerts.hear(playback, words)
        XCTAssertEqual(alerts.error?.closable, false)
        XCTAssertEqual(alerts.error?.title, words("State_ReceiverAsking", "Kitchen"))
        playback.receiverAsking = ""
        alerts.hear(playback, words)
        XCTAssertNil(alerts.error)
    }

    func testADamagedTracksLineStaysClosedForThatTrack() {
        let alerts = Alerts()
        var snapshot = playing()
        let entry = Server.QueueEntry(id: 7, source: .init("/music/02 One.flac", .init()), title: "One", artist: "", album: "", albumId: 0,
                                      automatic: false, file: 0, favorite: false)
        var entries = snapshot.queue.entries.__getUnsafe().pointee
        entries.push_back(entry)
        snapshot.queue.entries = .init(entries)
        snapshot.queueEntryId = 7
        func damaged(_ places: Int, _ path: std.string = "/music/02 One.flac") -> String? {
            snapshot.playback.pathUtf8 = path
            snapshot.playback.damage.clear()
            for place in 0..<places { snapshot.playback.damage.push_back(UInt64(place * 44_100)) }
            alerts.take(snapshot, words)
            return alerts.damaged?.message
        }
        XCTAssertNil(damaged(0))
        XCTAssertEqual(damaged(1), words("Playback_DamagedAt", "0:00"))
        XCTAssertEqual(alerts.damaged?.title, words("Playback_Damaged", "One"))
        XCTAssertEqual(damaged(2), words("Playback_DamagedAt", "0:00, 0:01"))
        XCTAssertEqual(damaged(6), words("Playback_DamagedAt", "0:00, 0:01, 0:02, 0:03, 0:04, …"))
        alerts.damaged = nil
        XCTAssertNil(damaged(7))
        XCTAssertNil(damaged(0))
        XCTAssertNotNil(damaged(1))
        alerts.damaged = nil
        XCTAssertNotNil(damaged(1, "/music/03 Two.flac"))
    }

    func testOnlyATrackSkippedWhileTheWindowFollowsIsTold() {
        let alerts = Alerts()
        func skip(_ serial: UInt64, zone: std.string) -> Server.Snapshot {
            var snapshot = Server.Snapshot(), skipped = Server.TrackSkipped()
            (skipped.serial, skipped.title) = (serial, "One")
            snapshot.playback.skipped = .init(skipped)
            snapshot.selectedZone = zone
            return snapshot
        }
        alerts.take(skip(1, zone: "a"), words)
        XCTAssertNil(alerts.skipped)
        alerts.take(skip(2, zone: "a"), words)
        XCTAssertEqual(alerts.skipped?.title, words("Playback_Skipped", "One"))
        alerts.skipped = nil
        alerts.take(skip(5, zone: "b"), words)
        XCTAssertNil(alerts.skipped)
    }

    func testASkippedTrackIsToldOnceInTheWindowsLanguage() {
        for language in ["zh-Hant", "en"] {
            let words = Words(language: language), alerts = Alerts()
            var snapshot = playing(rate: 48000, bits: 24), skipped = Server.TrackSkipped()
            snapshot.playback.revision = 1
            alerts.take(snapshot, words)
            var source = camel.audio.SourceInfo()
            (source.sampleRate, source.channels, source.bitsPerSample) = (48000, 6, 24)
            (skipped.serial, skipped.title, skipped.code) = (1, "One", .FormatNotSupported)
            (skipped.format, skipped.source, skipped.detail) = (.init(camel.audio.AudioFormat.Flac), .init(source), "no bit-perfect format")
            snapshot.playback.error = .init(camel.audio.ErrorCode.FormatNotSupported)
            snapshot.playback.errorDetail = skipped.detail
            snapshot.playback.revision = 2
            alerts.take(snapshot, words)
            snapshot.playback.skipped = .init(skipped)
            for revision: UInt64 in [2, 3] {
                snapshot.playback.revision = revision
                alerts.take(snapshot, words)
                XCTAssertNil(alerts.error)
                XCTAssertEqual(alerts.skipped, .init(title: words("Playback_Skipped", "One"),
                                                     message: words("Error_FormatRefused", "FLAC · 24-bit / 48 kHz · 6 ch")))
            }
            XCTAssertFalse(words("Error_FormatNotSupported").contains(language == "en" ? "skipped" : "略過"))

            let later = Alerts()
            later.take(snapshot, words)
            XCTAssertNil(later.error)
            XCTAssertNotNil(later.skipped)
            snapshot.playback.revision = 4
            snapshot.playback.error = .init(camel.audio.ErrorCode.DeviceLost)
            snapshot.playback.errorDetail = "gone"
            later.take(snapshot, words)
            XCTAssertEqual(later.error?.title, words("Error_DeviceLost"))
        }
    }

    func testTheClockPassesOverWhatWasSaidBeforeASeek() {
        let time = PlayClock()
        var snapshot = playing(), stamp = Server.CommandStamp()
        (snapshot.playback.position, snapshot.playback.total) = (44100, 441_000)
        time.take(snapshot)
        XCTAssertEqual([time.position, time.total], [1, 10])
        stamp.id = 5
        time.seek(to: 8, stamp, run: snapshot.run)
        time.take(snapshot)
        XCTAssertEqual(time.position, 8)
        snapshot.command.id = 5
        snapshot.playback.position = 44100 * 9
        time.take(snapshot)
        XCTAssertEqual(time.position, 9)
    }

    func testTheLinesOfAStampAreLitTogether() {
        func line(_ ms: UInt32?, _ text: String) -> Server.LyricLine {
            var line = Server.LyricLine()
            if let ms { line.ms = .init(ms) }
            line.text = std.string(text)
            return line
        }
        var lyrics = Server.Lyrics()
        lyrics.synced = true
        for each in [line(1000, "one"), line(1000, "一"), line(4000, "two")] { lyrics.lines.push_back(each) }
        let verses = Verses(lyrics)
        XCTAssertEqual(verses.all.map(\.lines), [["one", "一"], ["two"]])
        XCTAssertEqual([0.5, 1, 3.9, 4, 99].map(verses.lit), [nil, 0, 0, 1, 1])

        var plain = Server.Lyrics()
        for text in ["one", "two"] { plain.lines.push_back(line(nil, text)) }
        XCTAssertEqual(Verses(plain).all.map(\.lines), [["one"], ["two"]])
        XCTAssertNil(Verses(plain).lit(at: 5))
    }

    func testTheQueueButtonLeavesNowPlayingForTheQueue() {
        let model = AppModel()
        XCTAssertTrue(model.queueAfterPress(false))
        XCTAssertFalse(model.queueAfterPress(true))
        for open in [false, true] {
            model.showNowPlaying(.Open)
            XCTAssertTrue(model.queueAfterPress(open))
            XCTAssertEqual(model.nowPlaying, .Closed)
        }
    }

    func testOpeningAPageLeavesNowPlaying() {
        let model = AppModel()
        model.toggleNowPlaying()
        XCTAssertTrue(model.canGoBack)
        model.open("Nora")
        XCTAssertEqual(model.nowPlaying, .Closed)
        model.toggleNowPlaying()
        model.goBack()
        XCTAssertEqual(model.trail.page, .person(Person(name: "Nora")))
        model.goBack()
        XCTAssertFalse(model.canGoBack)
    }

    func testAPeriodStartsAtLocalMidnightAndAWeekOnMonday() {
        var calendar = Period.calendar
        calendar.timeZone = TimeZone(identifier: "Europe/Berlin")!
        func day(_ year: Int, _ month: Int, _ day: Int) -> Date { calendar.date(from: DateComponents(year: year, month: month, day: day))! }
        let now = day(2026, 10, 25).addingTimeInterval(20 * 3600)
        XCTAssertEqual(Period.today.span(now, calendar), .init(from: day(2026, 10, 25), first: day(2026, 10, 19), last: day(2026, 10, 25)))
        XCTAssertEqual(Period.week.span(now, calendar), .init(from: day(2026, 10, 19), first: day(2026, 10, 19), last: day(2026, 10, 25)))
        XCTAssertEqual(Period.month.span(now, calendar), .init(from: day(2026, 10, 1), first: day(2026, 10, 1), last: day(2026, 10, 31)))
        XCTAssertEqual(Period.year.span(now, calendar),
                       .init(from: day(2026, 1, 1), first: day(2026, 1, 1), last: day(2026, 12, 1), months: true))
        let month = Bar.all([Bar(day: "2026-10-26", ms: 5, plays: 1)], Period.month.span(now, calendar), calendar)
        XCTAssertEqual(month.count, 31)
        XCTAssertEqual(month.map(\.ms).firstIndex(of: 5), 25)
        let all = Bar.all([Bar(day: "2025-11-01", ms: 1, plays: 1)], Period.allTime.span(now, calendar), calendar)
        XCTAssertEqual([all.first?.day, all.last?.day], ["2025-11-01", "2026-10-01"])
        XCTAssertEqual(Bar.ticks(31, slot: 10, label: 28, width: 310, months: false).map(\.bar), [0, 7, 14, 21, 28])
    }

    func testAGroupsSourceAndTheNumbersThatLack() {
        XCTAssertEqual(Row(value: "Rock").genreSource?.kind, .Genre)
        XCTAssertEqual(Row(value: "1977").yearSource?.id, 1977)
        XCTAssertNil(Row(value: "0").yearSource)
        XCTAssertNil(Row(value: "").genreSource)
        XCTAssertEqual(HealthPage.numbers([(1, 3), (1, 7)]), "3, 7")
        XCTAssertEqual(HealthPage.numbers([(1, 3), (2, 7)]), "1-3, 2-7")
    }

    func testTheFolderTreesLines() {
        func folder(_ id: Int64, _ depth: Int) -> Row { Row(id: id, folder: true, depth: depth) }
        let rows = [folder(1, 0), folder(2, 1), Row(id: 7, depth: 2), Row(id: 8, depth: 1), folder(3, 0)]
        XCTAssertEqual(FolderTree.below(0, in: rows), 1..<4)
        XCTAssertEqual(FolderTree.below(1, in: rows), 2..<3)
        XCTAssertEqual(FolderTree.below(4, in: rows), 5..<5)
        XCTAssertEqual(FolderTree.parent(2, in: rows), 1)
        XCTAssertEqual(FolderTree.parent(3, in: rows), 0)
        XCTAssertNil(FolderTree.parent(4, in: rows))
    }

    func testAFilesDetails() {
        let words = Words(language: "en")
        XCTAssertEqual(words.fieldName("ARTIST", "TPE1"), "Artist (TPE1)")
        XCTAssertEqual(words.fieldName("ARTIST", "TPE1", withKey: false), "Artist")
        XCTAssertEqual(words.fieldName("COMMENT:a:b", "COMM"), words.fieldName("COMMENT", "", withKey: false) + " · a:b (COMM)")
        XCTAssertEqual(words.fieldName("", "TXXX:X"), "TXXX:X")
        XCTAssertEqual(words.fieldName("NOSUCHFIELD", "XYZ"), "XYZ")
        var details = Server.FileDetails()
        (details.format, details.sampleRate, details.bitrateKbps) = ("DSD", 2_822_400, 5645)
        (details.size, details.trackGain, details.trackPeak) = (.init(30_714_317), .init(-6.5), .init(0.5))
        XCTAssertEqual(words.sections(details).first?.lines.map(\.value),
                       ["DSD", "2.822 MHz (DSD64)", "5,645 kbps", "29.3 MB (30,714,317 bytes)", "-6.50 dB", "0.500000"])
    }

    func testAWaveformsBarsAreTheirLoudestPeaks() {
        XCTAssertEqual(Waveform.bars([1, 9, 3, 4], 2), [9, 4])
        XCTAssertEqual(Waveform.bars([1, 9], 4), [1, 1, 9, 9])
    }

    func testTheQueueIsMovedClearedAndBroughtBack() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "camel-queue-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        setenv("CAMELPLAYER_DATA", folder.path, 1)
        defer {
            unsetenv("CAMELPLAYER_DATA")
            try? FileManager.default.removeItem(at: folder)
        }
        let model = AppModel()
        await model.open()
        func settle(_ done: () -> Bool) async {
            for _ in 0..<200 where !done() { try? await Task.sleep(for: .milliseconds(10)) }
        }
        func titles() -> [String] { (0..<model.queue.rows.total).compactMap { model.queue.rows[$0]?.title } }
        model.queue(.QueueAdd, ["/music/one.flac", "/music/two.flac", "/music/three.flac"])
        await settle { model.queue.ids.count == 3 }
        XCTAssertEqual(titles(), ["one", "two", "three"])

        model.moveEntries([0], to: 3)
        XCTAssertEqual(titles(), ["two", "three", "one"], "before the Server tells of it")
        await settle { model.shown.queue.entries.first?.id == model.queue.ids[0] }
        XCTAssertEqual(titles(), ["two", "three", "one"])

        model.moveEntries([11], to: 10)
        XCTAssertEqual(titles(), ["two", "three", "one"])

        model.clearQueue()
        await settle { model.queue.ids.isEmpty }
        XCTAssertEqual(model.queue.rows.total, 0)
        let cleared = try XCTUnwrap(model.notice?.cleared)
        model.undoClear(cleared)
        await settle { model.queue.ids.count == 3 }
        XCTAssertEqual(titles(), ["two", "three", "one"])
        await model.close()
    }
}
