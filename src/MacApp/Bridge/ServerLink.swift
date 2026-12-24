// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import Foundation

typealias Server = camel.server
typealias Bridge = camel.mac

enum ServerFault: Error, Equatable {
    case cancelled
    case changed
    case newer(String)
    case libraryBusy(String)
    case settingsBusy(String)
    /// The CamelPlayer controlled: see the bridge's FaultKind. `needsCode` is another one tried in its place.
    case unreached, notPaired, needsCode
    case serverTooOld(String), thisTooOld(String)
    /// What failed in English, for the log, and the key of what the windows say of it.
    case other(String, why: String = "Reason_other")

    init(_ fault: Bridge.Fault) {
        switch fault.kind {
        case .Cancelled: self = .cancelled
        case .Changed: self = .changed
        case .Newer: self = .newer(String(fault.detail))
        case .LibraryBusy: self = .libraryBusy(String(fault.detail))
        case .SettingsBusy: self = .settingsBusy(String(fault.detail))
        case .Unreached: self = .unreached
        case .NotPaired: self = .notPaired
        case .ServerTooOld: self = .serverTooOld(String(fault.detail))
        case .ThisTooOld: self = .thisTooOld(String(fault.detail))
        default: self = .other(String(fault.detail), why: String(fault.why))
        }
    }
}

/// What a bridge call gives: a value, or the fault that took its place.
protocol ServerOutcome: SendableMetatype {
    associatedtype Answer
    var result: Result<Answer, ServerFault> { get }
}

/// C++ values handed from one thread to another, never shared.
struct Handed<Value>: @unchecked Sendable {
    let value: Value
}

/// What the Server's worker holds in place of the link, which may be going away as an event comes.
private final class Relay: @unchecked Sendable {
    weak var link: ServerLink?
}

/// On the Server's worker; a closure written in the link would be taken to run on the main actor and trap.
private func tellLink(context: UnsafeMutableRawPointer?, snapshot: UnsafePointer<Server.Snapshot>?) {
    let relay = Unmanaged<Relay>.fromOpaque(context!).takeUnretainedValue()
    let told = Handed(value: snapshot!.pointee)
    DispatchQueue.main.async {
        MainActor.assumeIsolated { relay.link?.take(told.value) }
    }
}

/// On a thread of the Server, once the updater waits for this app to quit.
private func quitForUpdate(context: UnsafeMutableRawPointer?) {
    let relay = Unmanaged<Relay>.fromOpaque(context!).takeUnretainedValue()
    DispatchQueue.main.async { MainActor.assumeIsolated { relay.link?.updated?() } }
}

/// The window's end of the Server: commands go out, and what the Server tells arrives on the main actor.
@MainActor
final class ServerLink {
    private(set) var snapshot: Server.Snapshot
    var changed: (() -> Void)?
    /// Every snapshot told, also those from before the last command sent was carried out.
    var heard: ((Server.Snapshot) -> Void)?

    /// A Control point updated this app: it is to quit for the updater.
    var updated: (() -> Void)?
    /// Another computer's CamelPlayer is controlled while false.
    let filesHere: Bool

    private nonisolated let bridge: Handed<Bridge.ServerBridge>
    private nonisolated let relay = Relay()
    private var cursor = Server.SnapshotCursor()
    /// The commands to another computer, whose answers the main thread does not wait for.
    private nonisolated let sends = DispatchQueue(label: "camel.commands", qos: .userInitiated)
    private var sending = 0
    private nonisolated static let reads = DispatchQueue(label: "camel.library", qos: .userInitiated, attributes: .concurrent)

    init(_ bridge: Bridge.ServerBridge) {
        self.bridge = Handed(value: bridge)
        filesHere = bridge.filesHere()
        snapshot = bridge.snapshot()
        _ = cursor.accept(snapshot)
        relay.link = self
        bridge.listen(Unmanaged.passUnretained(relay).toOpaque(), tellLink)
        bridge.onUpdate(Unmanaged.passUnretained(relay).toOpaque(), quitForUpdate)
    }

    /// Opens the player's own Server, which may take seconds on a large library.
    static func open() async throws -> ServerLink {
        ServerLink(try await answer { _ in Bridge.openServer() })
    }

    /// As the Server stands now, with the position the last event leaves out.
    var now: Server.Snapshot { bridge.value.snapshot() }
    var dataRecovery: Server.DataRecovery { bridge.value.dataRecovery() }
    var discord: Server.DiscordStatus { bridge.value.discordStatus() }

    func serves(_ feature: String) -> Bool { bridge.value.serves(std.string(feature)) }
    var state: Bridge.LinkState { bridge.value.linkState() }
    var device: String { String(bridge.value.ownDevice()) }
    var serverVersion: String { String(bridge.value.serverVersion()) }
    var serverName: String { String(bridge.value.serverName()) }
    /// The Control points connected to this Mac's own Server.
    var connected: [String] {
        guard filesHere, snapshot.settings.allowControl else { return [] }
        return ((try? bridge.value.pairedDevices().result.get()) ?? []).filter(\.connected).map { String($0.name) }
    }

    nonisolated func reach() async -> String {
        let bridge = bridge
        return await Task.detached { String(bridge.value.reach()) }.value
    }

    nonisolated func dspSummary(_ settings: Handed<Server.SettingsDto>, _ rate: UInt32) async -> Handed<Bridge.DspSummary> {
        let bridge = bridge
        return await Task.detached { Handed(value: bridge.value.dspSummary(settings.value, rate)) }.value
    }

    func tellDiscord(_ words: Words) {
        func text(_ key: String) -> std.string { std.string(words("Lamp_\(key)")) }
        bridge.value.setDiscordTexts(Server.DiscordTexts(
            bitPerfect: text("BitPerfect"), lossless: text("Lossless"), processed: text("Processed"), lossy: text("Lossy")))
    }

    /// `taken` is told the command's stamp, or nothing for one that was not taken.
    func submit(_ command: Server.Command, taken: @escaping @MainActor (Server.CommandStamp?) -> Void = { _ in }) {
        if filesHere { return taken(expect(bridge.value.submit(command).result)) }
        sending += 1
        let bridge = bridge, command = Handed(value: command), taken = Handed(value: taken)
        sends.async {
            let result = Handed(value: bridge.value.submit(command.value).result)
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    taken.value(self.expect(result.value))
                    self.sending -= 1
                    // Of what was told meanwhile, the latest.
                    self.accept(bridge.value.snapshot())
                }
            }
        }
    }

    private func expect(_ result: Result<Server.CommandStamp, ServerFault>) -> Server.CommandStamp? {
        switch result {
        case .success(let stamp):
            cursor.expect(stamp)
            return stamp
        case .failure(let fault):
            NSLog("CamelPlayer: a command was not taken: \(fault)")
            return nil
        }
    }

    /// Until the commands sent are carried out.
    func waitIdle() async {
        await withCheckedContinuation { done in sends.async { done.resume() } }
        _ = try? await read { bridge, _ in bridge.waitIdle() }
    }

    /// A library call away from the main thread, which ends early when its task is cancelled.
    nonisolated func read<Outcome: ServerOutcome>(
        _ call: @escaping @Sendable (Bridge.ServerBridge, Server.CancellationToken) -> Outcome
    ) async throws -> Outcome.Answer {
        let bridge = bridge
        return try await Self.answer { call(bridge.value, $0) }
    }

    nonisolated static func answer<Outcome: ServerOutcome>(
        _ call: @escaping @Sendable (Server.CancellationToken) -> Outcome
    ) async throws -> Outcome.Answer {
        let token = Handed(value: Server.CancellationToken())
        let answered: Handed<Result<Outcome.Answer, ServerFault>> = await withTaskCancellationHandler {
            await withCheckedContinuation { done in
                reads.async { done.resume(returning: Handed(value: call(token.value).result)) }
            }
        } onCancel: {
            var token = token.value
            token.cancel()
        }
        return try answered.value.get()
    }

    /// Ends what the Server tells and closes it; saving the queue and the library may take a while.
    func close() async {
        bridge.value.listen(nil, nil)
        let bridge = bridge
        await withCheckedContinuation { done in
            sends.async {
                bridge.value.shutdown()
                done.resume()
            }
        }
    }

    deinit {
        bridge.value.listen(nil, nil)
    }

    fileprivate func take(_ told: Server.Snapshot) {
        heard?(told)
        accept(told)
    }

    /// Not while a command is on its way: this may be from before it, and would undo in the window what it asks for.
    private func accept(_ told: Server.Snapshot) {
        guard sending == 0, cursor.accept(told) else { return }
        snapshot = told
        changed?()
    }
}

extension Bridge.BridgeOutcome: ServerOutcome {
    var result: Result<Bridge.ServerBridge, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.DevicesOutcome: ServerOutcome {
    var result: Result<[Bridge.PairedDevice], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.FoldersOutcome: ServerOutcome {
    var result: Result<[Server.ServerFolder], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.ServerUpdateOutcome: ServerOutcome {
    var result: Result<Bridge.ServerUpdate, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.PairingOutcome: ServerOutcome {
    var result: Result<Bridge.Pairing, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.FoundOutcome: ServerOutcome {
    var result: Result<[Server.FoundServer], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.StampOutcome: ServerOutcome {
    var result: Result<Server.CommandStamp, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.TrackRowsOutcome: ServerOutcome {
    var result: Result<Server.LibraryTrackRowPage, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.TracksOutcome: ServerOutcome {
    var result: Result<Server.LibraryTrackPage, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.AlbumsOutcome: ServerOutcome {
    var result: Result<Server.LibraryAlbumPage, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.GroupsOutcome: ServerOutcome {
    var result: Result<Server.LibraryGroupPage, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.SearchOutcome: ServerOutcome {
    var result: Result<Server.LibrarySearchResults, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.PlaylistOutcome: ServerOutcome {
    var result: Result<Server.PlaylistPage, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.RootsOutcome: ServerOutcome {
    var result: Result<[Server.LibraryRootInfo], ServerFault> {
        value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault))
    }
}
extension Bridge.InitialsOutcome: ServerOutcome {
    var result: Result<[Server.LibraryInitial], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.CreditsOutcome: ServerOutcome {
    var result: Result<[[Server.LibraryNamePart]], ServerFault> { value.value.map { .success($0.map { Array($0) }) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.AlbumOutcome: ServerOutcome {
    var result: Result<Server.LibraryAlbumDetail, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.ArtistOutcome: ServerOutcome {
    var result: Result<Server.LibraryArtistPage, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.PictureOutcome: ServerOutcome {
    var result: Result<Server.ArtistPicture, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.LyricsOutcome: ServerOutcome {
    var result: Result<Server.Lyrics, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.StatisticsOutcome: ServerOutcome {
    var result: Result<Server.PlayStatistics, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.FolderOutcome: ServerOutcome {
    var result: Result<Server.LibraryFolderListing, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.TrackListOutcome: ServerOutcome {
    var result: Result<[Server.LibraryTrackRow], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.IdsOutcome: ServerOutcome {
    var result: Result<[Int64], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.HealthOutcome: ServerOutcome {
    var result: Result<Server.LibraryHealth, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.TextsOutcome: ServerOutcome {
    var result: Result<Bridge.Texts, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.ImpulseOutcome: ServerOutcome {
    var result: Result<Bridge.ImpulseAbout, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.DetailsOutcome: ServerOutcome {
    var result: Result<Server.FileDetails, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.FixesOutcome: ServerOutcome {
    var result: Result<Bridge.AlbumFixes, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.MergeOutcome: ServerOutcome {
    var result: Result<[Server.LibraryAlbumInFolder], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.PlaylistsOutcome: ServerOutcome {
    var result: Result<[Server.PlaylistSummary], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.PreviewOutcome: ServerOutcome {
    var result: Result<Server.SelectionPreview, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.ChangeOutcome: ServerOutcome {
    var result: Result<Server.PlaylistChange, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.NumberOutcome: ServerOutcome {
    var result: Result<Int64, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.DoneOutcome: ServerOutcome {
    var result: Result<Bool, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.ContentsOutcome: ServerOutcome {
    var result: Result<Server.LibraryRootContents, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.ScanStartOutcome: ServerOutcome {
    var result: Result<Server.LibraryScanStart, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.ScanOutcome: ServerOutcome {
    var result: Result<Server.LibraryScanProgress, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.LoudnessOutcome: ServerOutcome {
    var result: Result<Server.LoudnessProgress, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.FileCheckOutcome: ServerOutcome {
    var result: Result<Server.FileCheckProgress, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
extension Bridge.ProblemsOutcome: ServerOutcome {
    var result: Result<[Server.FileProblem], ServerFault> { value.value.map { .success(Array($0)) } ?? .failure(ServerFault(fault)) }
}
extension Bridge.PeaksOutcome: ServerOutcome {
    var result: Result<[UInt8]?, ServerFault> {
        fault.kind == .None ? .success(value.value.map { Array($0) }) : .failure(ServerFault(fault))
    }
}
extension Bridge.PathOutcome: ServerOutcome {
    var result: Result<String?, ServerFault> {
        fault.kind == .None ? .success(value.value.map { String($0) }) : .failure(ServerFault(fault))
    }
}

extension Bridge.Revision {
    init(from revision: UInt64?) {
        self = revision.map { Bridge.Revision($0) } ?? Bridge.Revision()
    }
}
extension Bridge.FolderId {
    init(from folder: Int64?) { self = folder.map { Bridge.FolderId($0) } ?? Bridge.FolderId() }
}
extension Bridge.ReleaseOutcome: ServerOutcome {
    /// Nothing when there is none.
    var result: Result<Server.update.Release?, ServerFault> {
        fault.kind == .None ? .success(value.value) : .failure(ServerFault(fault))
    }
}
extension Bridge.CheckOutcome: ServerOutcome {
    /// Nothing for a build without a list to check against.
    var result: Result<Server.update.InstallCheck?, ServerFault> {
        fault.kind == .None ? .success(value.value) : .failure(ServerFault(fault))
    }
}
extension Bridge.PreparedOutcome: ServerOutcome {
    var result: Result<Server.update.Prepared, ServerFault> { value.value.map(Result.success) ?? .failure(ServerFault(fault)) }
}
