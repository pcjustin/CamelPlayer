// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import Observation

/// The track the playback bar shows.
struct BarTrack: Equatable {
    var path = "", title = "", artist = "", album = ""
    var albumID: Int64 = 0
    /// Its library file; 0 outside the library.
    var file: Int64 = 0
    var favorite = false

    init() {}

    init(_ snapshot: Server.Snapshot) {
        path = String(snapshot.playback.pathUtf8)
        guard !path.isEmpty else { return }
        let place = Bridge.placeOf(snapshot.queue.entries, snapshot.queueEntryId)
        if place >= 0 {
            let entry = Bridge.entryAt(snapshot.queue.entries, place)
            (title, artist, album) = (String(entry.title), String(entry.artist), String(entry.album))
            (albumID, file, favorite) = (entry.albumId, entry.file, entry.favorite)
        }
        if title.isEmpty { title = fileTitle(path) }
    }
}

/// What stands for the title of a track without one.
func fileTitle(_ path: String) -> String { URL(filePath: fileName(path)).deletingPathExtension().lastPathComponent }

func fileName(_ path: String) -> String { pathParts(path).last ?? "" }

/// The folders and the file, of a Windows Server's path too.
func pathParts(_ path: String) -> [String] {
    path.split(separator: path.hasPrefix("\\\\") || path.dropFirst().hasPrefix(":\\") ? "\\" : "/").map(String.init)
}

extension Server.PlaybackSnapshot {
    func seconds(_ frames: UInt64) -> Double {
        guard let rate = source.value?.sampleRate, rate > 0 else { return 0 }
        return Double(frames) / Double(rate)
    }
}

/// How far the track is, apart from the rest of the bar as it changes several times a second.
@MainActor
@Observable
final class PlayClock {
    private(set) var position = 0.0
    private(set) var total = 0.0

    /// The seek the snapshots from before are passed over for.
    @ObservationIgnored private var sought: (command: UInt64, run: UInt64)?

    func take(_ snapshot: Server.Snapshot) {
        if let sought, snapshot.run == sought.run, snapshot.command.id < sought.command { return }
        sought = nil
        let playback = snapshot.playback
        let next = (playback.seconds(playback.position), playback.seconds(playback.total))
        if next.0 != position { position = next.0 }
        if next.1 != total { total = next.1 }
    }

    func seek(to seconds: Double, _ stamp: Server.CommandStamp, run: UInt64) {
        sought = (stamp.id, run)
        position = seconds
    }
}

/// The lines over the playback bar: what failed, what it waits for, a receiver that left and a track skipped.
@MainActor
@Observable
final class Alerts {
    struct Bar: Equatable {
        var kind = InfoBar.Kind.warning
        var title: String
        var message = ""
        var closable = true
    }

    var error: Bar?
    var receiver: Bar?
    var skipped: Bar?
    var damaged: Bar?

    /// What this window asked for; another's failure is told by its own.
    @ObservationIgnored private var own = ui.OwnWork()
    @ObservationIgnored private var zone = ""
    @ObservationIgnored private var revision: UInt64 = 0
    @ObservationIgnored private var command: UInt64 = 0
    @ObservationIgnored private var finished: UInt64 = 0
    @ObservationIgnored private var left: UInt64 = 0
    @ObservationIgnored private var skips: UInt64?
    @ObservationIgnored private var asking = ""
    @ObservationIgnored private var damage: (path: String, count: Int) = ("", 0)

    /// A receiver waits while it opens for the command just sent, so this is heard before that command is done.
    func hear(_ playback: Server.PlaybackSnapshot, _ words: Words) {
        let name = String(playback.receiverAsking)
        guard name != asking else { return }
        asking = name
        if !name.isEmpty { error = ask(words) } else if error?.kind == .told { error = nil }
    }

    func close() {
        if error != nil { revision = .max }
        (error, receiver, skipped, damaged) = (nil, nil, nil, nil)
    }

    func submitted(_ id: UInt64, _ command: Server.Command) {
        own.submitted(id, command.kind, command.kind == .AddLibraryRoot ? command.path : "")
    }

    /// A line closed stays closed until there is something new.
    func take(_ snapshot: Server.Snapshot, _ words: Words) {
        let playback = snapshot.playback, backend = snapshot.settings.backend
        func failed(_ failure: Server.Failure) { error = Bar(words, failure.code, String(failure.detail), backend) }

        let selected = String(snapshot.selectedZone), another = selected != zone
        if another { (zone, skips) = (selected, nil) }
        // The error of the track just skipped, which the skip tells of.
        let skip = playback.skipped.value
        let standing = skip.map { playback.error.value == $0.code && playback.errorDetail == $0.detail } ?? false
        if another || playback.revision != revision {
            revision = playback.revision
            if let code = playback.error.value, !standing {
                error = Bar(words, code, String(playback.errorDetail), backend)
            } else if !asking.isEmpty {
                error = ask(words)
            } else if let seconds = playback.bufferingSeconds.value {
                error = Bar(title: words("State_Buffering", "\(seconds)"), message: words("State_BufferingDetail"), closable: false)
            } else if error != nil {
                error = nil
            }
        }
        if snapshot.command.id != command {
            command = snapshot.command.id
            if own.asked(command), let failure = snapshot.commandError.value {
                failed(failure)
                if !failure.zone.empty() { error?.title = words("Zone_InUseBy", Zones(snapshot, words).holder(failure.zone)) }
            }
        }
        if snapshot.finished.command != finished {
            finished = snapshot.finished.command
            if let work = own.failed(snapshot.finished).value {
                failed(work.failure)
                if !work.folder.empty() {
                    error?.title = words("ServerFolder_NotAdded")
                    if work.failure.code == .FileOpen { error?.message = words("ServerFolder_Unreadable", String(work.folder)) }
                }
            }
        }
        if let gone = playback.receiverLeft.value, gone.serial != left {
            left = gone.serial
            receiver = Bar(title: words("Output_ReceiverLeft", String(gone.name)),
                           message: words.reason(gone.code, String(gone.detail), .AirPlay) ?? words.error(gone.code))
        }
        // What was skipped before the window followed the zone is told only while its error stands.
        let serial = skip?.serial ?? 0
        if let skip, serial != skips ?? (standing ? 0 : serial) {
            skipped = Bar(title: words("Playback_Skipped", String(skip.title)), message: words.reason(skip))
            if standing { error = nil }
        }
        skips = serial
        let path = String(playback.pathUtf8), at = playback.damage.map { clock(Int64(playback.seconds($0) * 1000)) }
        if path != damage.path || at.count != damage.count {
            damage = (path, at.count)
            damaged = at.isEmpty ? nil : Bar(title: words("Playback_Damaged", fileTitle(path)),
                                             message: words("Playback_DamagedAt", at.prefix(5).joined(separator: ", ")))
        }
    }

    private func ask(_ words: Words) -> Bar {
        Bar(kind: .told, title: words("State_ReceiverAsking", asking), message: words("State_ReceiverAskingDetail"), closable: false)
    }
}

extension Alerts.Bar {
    /// The title says what is wrong; only a driver's own message and an unknown error add their detail.
    init(_ words: Words, _ code: camel.audio.ErrorCode, _ detail: String, _ backend: camel.Backend) {
        let reason = words.reason(code, detail, backend)
        self.init(title: reason ?? words.error(code), message: reason == nil && (code == .Other || code == .DriverError) ? detail : "")
    }
}

extension Words {
    func error(_ code: camel.audio.ErrorCode) -> String { self(String(Bridge.errorKey(code))) }

    func why(_ error: any Error) -> String {
        if case .other(_, let why) = error as? ServerFault { self(why) } else { self("Reason_other") }
    }

    func unpaired(_ label: String, _ failure: Server.Failure) -> String {
        failure.code == .AccessDenied ? self("AirPlay_PairWrong")
            : self("AirPlay_PairFailed", label, failure.code == .DeviceNotFound ? error(failure.code) : self("Reason_other"))
    }

    /// Why the output plays with another value than the one set; a sentence only a newer Server has stays as it is.
    func adjusted(_ sentence: std.string) -> String {
        guard let found = camel.audio.adjustmentOf(sentence).value else { return String(sentence) }
        func value(_ told: std.string) -> String {
            let key = String(camel.audio.adjustmentValueKey(told))
            return key.isEmpty ? String(told) : self(key)
        }
        let setting = self(String(found.setting))
        return found.requested.empty() ? setting : self("Adjusted_Line", setting, value(found.requested), value(found.active))
    }

    func reason(_ skip: Server.TrackSkipped) -> String {
        guard skip.code == .FormatNotSupported, let format = skip.format.value, let source = skip.source.value else { return error(skip.code) }
        return self("Error_FormatRefused", String(Bridge.playingFormat(format, source, .init())) + " · \(source.channels) ch")
    }

    func reason(_ code: camel.audio.ErrorCode, _ detail: String, _ backend: camel.Backend) -> String? {
        let key = String(Bridge.reasonKey(code, std.string(detail), backend))
        return key.isEmpty ? nil : self(key)
    }
}

/// What the play button shows.
struct PlayState: Equatable {
    var pauses = false
    var waits = false
    var error = false
    var action = "", tip = ""
    /// Said to a screen reader as it changes.
    var said = ""

    init(_ playback: Server.PlaybackSnapshot, _ backend: camel.Backend, _ words: Words) {
        let playing = playback.state == .Playing, buffering = playback.bufferingSeconds.value
        error = playback.error.value != nil
        let waiting = !error && buffering == nil && playing && playback.waitingForPlayer
        waits = !error && buffering != nil || waiting
        pauses = playing || buffering != nil
        action = words(pauses ? "Tip_Pause" : "Tip_Play")
        tip = playback.error.value.map { words.reason($0, String(playback.errorDetail), backend) ?? words.error($0) }
            ?? buffering.map { words("State_Buffering", "\($0)") }
            ?? (waiting ? words("State_WaitingForPlayer") : action)
        said = error || waits ? tip : words(playing ? "State_Playing" : playback.state == .Paused ? "State_Paused" : "State_Stopped")
    }
}

// What the playback bar does.
extension AppModel {
    func seek(to seconds: Double) {
        guard let link, let rate = shown.playback.source.value?.sampleRate else { return }
        var command = Server.Command()
        command.kind = .Seek
        command.frame = UInt64(max(0, seconds) * Double(rate))
        let run = link.snapshot.run
        submit(command) { [time] in if let stamp = $0 { time.seek(to: seconds, stamp, run: run) } }
    }

    func shuffle() {
        var command = Server.Command()
        command.kind = .SetShuffle
        command.shuffle = .init(!shown.queue.shuffle)
        submit(command)
    }

    func nextRepeat() {
        var command = Server.Command()
        command.kind = .SetRepeat
        command.repeat = .init(shown.queue.repeat == .Off ? camel.RepeatMode.One : shown.queue.repeat == .One ? .All : .Off)
        submit(command)
    }

    func openPlayingAlbum() {
        if track.albumID > 0 { open(.album(track.albumID, title: track.album)) }
    }

    // MARK: Volume

    /// What the volume button's panel moves: nothing while the level is fixed or the player's cannot be read.
    enum Volume: Equatable { case fixed(title: String), software(Double, muted: Bool), player(Int, shown: String, muted: Bool) }

    var volume: Volume {
        let playback = shown.playback
        switch settings.volume.mode {
        case .Software: return .software(settings.volume.db, muted: settings.volume.muted)
        case .Player:
            guard let level = playback.playerVolume.value else {
                return .fixed(title: words(settings.backend == .HQPlayer ? "Volume_HQPlayerUnknown" : "Volume_PlayerUnknown"))
            }
            let shown = playback.playerVolumeDb.value.map(decibels) ?? "\(level)"
            return .player(Int(level), shown: shown, muted: playback.playerMuted)
        default: return .fixed(title: words("Volume_Fixed"))
        }
    }

    /// Moves the level by so many dB, or steps of a player's own.
    func turn(by step: Double) {
        switch volume {
        case .software(let db, _): setVolume(db + step)
        case .player(let level, _, _): setPlayerVolume(level + Int(step))
        case .fixed: break
        }
    }

    func setVolume(_ db: Double) {
        let db = min(max((db * 2).rounded() / 2, Bridge.quietestDb()), 0)
        if db != settings.volume.db { changeSoon { $0.volume.db = db } }
    }

    func setPlayerVolume(_ level: Int) {
        var command = Server.Command()
        command.kind = .SetPlayerVolume
        command.playerVolume = .init(UInt32(min(max(level, 0), 100)))
        submit(command)
    }

    func setReceiverVolume(_ receiver: String, _ level: Int) {
        var command = Server.Command()
        command.kind = .SetReceiverVolume
        command.receiver = std.string(receiver)
        command.playerVolume = .init(UInt32(level))
        submit(command)
    }

    func mute() {
        if case .player(_, _, let muted) = volume {
            var command = Server.Command()
            command.kind = .SetPlayerMute
            command.playerMute = .init(!muted)
            submit(command)
        } else { change { $0.volume.muted.toggle() } }
    }

    // MARK: Sleep timer

    var sleep: Server.SleepTimerState? { zone(String(shown.selectedZone))?.sleep.value }

    func setSleep(_ kind: Server.SleepKind?, minutes: Int = 0) {
        var command = Server.Command()
        command.kind = .SetSleepTimer
        if let kind { command.sleep = .init(Server.SleepRequest(kind: kind, minutes: UInt32(minutes))) }
        submit(command)
    }

    /// `other` adds a time of one's own, which is asked for over the window.
    func sleepMenu(other: Bool) -> [MenuEntry] {
        var timers = [
            MenuEntry(title: words("Sleep_AfterTrack.Text")) { self.setSleep(.AfterTrack) },
            MenuEntry(title: words("Sleep_AfterAlbum.Text")) { self.setSleep(.AfterAlbum) },
            .separator,
        ]
        timers += [15, 30, 45, 60].map { minutes in
            MenuEntry(title: words("Sleep_Minutes", "\(minutes)")) { self.setSleep(.AtTime, minutes: minutes) }
        }
        if other { timers.append(MenuEntry(title: words("Sleep_Other.Text")) { Task { await self.askSleep() } }) }
        return timers + [.separator, MenuEntry(title: words("Sleep_Cancel.Text"), enabled: sleep != nil) { self.setSleep(nil) }]
    }

    /// The play button's own menu.
    func playMenu() -> [MenuEntry] {
        [MenuEntry(title: words("Tip_Stop"), icon: .stop) { self.submit(.Stop) },
         MenuEntry(title: words("Sleep_Menu.Text"), icon: .weatherMoon, enabled: serves("sleepTimer"), children: sleepMenu(other: true))]
    }

    private func askSleep() async {
        let minutes = await Dialog.text(
            words("Sleep_OtherTitle"), label: words("Sleep_MinutesLabel"), value: "90", primary: words("Sleep_Start"),
            cancel: words("Reset_Cancel")
        ) { (1...600).contains(Int($0.trimmed) ?? 0) }
        if let minutes = minutes.flatMap({ Int($0.trimmed) }) { setSleep(.AtTime, minutes: minutes) }
    }

    // MARK: DSP

    /// Turns each step of the DSP on or off and switches EQ presets.
    func dspMenu(settings open: @escaping @MainActor () -> Void) -> [MenuEntry] {
        func toggle(_ title: String, _ on: Bool, enabled: Bool = true, _ flip: @escaping (inout Server.SettingsDto) -> Void) -> MenuEntry {
            MenuEntry(title: words(title), checked: on, enabled: enabled) { self.change(flip) }
        }
        var entries = [toggle("Dsp_NodeMono", settings.mono) { $0.mono.toggle() }, .separator,
                       MenuEntry(title: words("Dsp_MenuForOutput", Zones(shown, words).selectedLabel), enabled: false) {}, .separator]
        for node in Bridge.dspOrder(settings) {
            switch node {
            case .Eq: entries.append(toggle("Dsp_NodeEq", settings.eq.enabled) { $0.eq.enabled.toggle() })
            case .Crossfeed: entries.append(toggle("Dsp_NodeCrossfeed", settings.crossfeed.enabled) { $0.crossfeed.enabled.toggle() })
            case .Convolution:
                let chosen = !settings.convolution.file.empty()
                entries.append(toggle("Dsp_NodeConvolution", settings.convolution.enabled && chosen, enabled: chosen) {
                    $0.convolution.enabled.toggle()
                })
            default: break
            }
        }
        let modes: [(camel.ReplayGainMode, String)] = [(.Off, "Off"), (.Track, "Track"), (.Album, "Album"), (.Auto, "Auto")]
        entries += [.separator, toggle("Settings_Crossfade.Text", settings.crossfade.enabled) { $0.crossfade.enabled.toggle() },
                    MenuEntry(title: words("Settings_ReplayGain.Text"), children: modes.map { mode, name in
                        toggle("Settings_ReplayGain\(name).Content", settings.replayGain.mode == mode) { $0.replayGain.mode = mode }
                    })]
        if !settings.eq.presets.empty() {
            let presets = settings.eq.presets.map { preset in
                MenuEntry(title: String(preset.name), checked: preset.name == settings.eq.preset) {
                    self.change { ($0.eq.bands, $0.eq.preset) = (preset.bands, preset.name) }
                }
            }
            entries += [.separator, MenuEntry(title: words("Dsp_MenuEqPresets"), children: presets)]
        }
        return entries + [.separator, MenuEntry(title: words("Dsp_MenuSettings"), action: open)]
    }
}

func decibels(_ db: Double) -> String { String(format: "%.1f dB", db) }
