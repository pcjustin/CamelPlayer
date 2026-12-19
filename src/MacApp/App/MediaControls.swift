// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer
import MediaPlayer

/// The media keys, Control Center and the lock screen: they show the track and send their commands back
/// (docs/Plan.md §8.4).
@MainActor
final class MediaControls {
    private let artwork: Artwork
    private var shown = BarTrack()
    private var state = Server.PlaybackState.Stopped
    private var length = 0.0
    /// The position told, and when; macOS counts on from there while the track plays.
    private var told = (position: 0.0, at: ContinuousClock.now)
    private var reading: Task<Void, Never>?
    private let center = MPNowPlayingInfoCenter.default()

    init(_ model: AppModel) {
        artwork = model.artwork
        let commands = MPRemoteCommandCenter.shared()
        func on(_ command: MPRemoteCommand, _ act: @escaping @MainActor @Sendable (AppModel, Double) -> Void) {
            command.addTarget { @Sendable [weak model] event in
                let seconds = (event as? MPChangePlaybackPositionCommandEvent)?.positionTime ?? 0
                Task { @MainActor in if let model { act(model, seconds) } }
                return .success
            }
        }
        on(commands.playCommand) { model, _ in model.submit(.Play) }
        on(commands.pauseCommand) { model, _ in model.submit(.Pause) }
        on(commands.togglePlayPauseCommand) { model, _ in model.submit(.TogglePause) }
        on(commands.stopCommand) { model, _ in model.submit(.Stop) }
        on(commands.nextTrackCommand) { model, _ in model.submit(.Next) }
        on(commands.previousTrackCommand) { model, _ in model.submit(.Previous) }
        on(commands.changePlaybackPositionCommand) { model, seconds in model.seek(to: seconds) }
    }

    func show(_ track: BarTrack, _ playback: Server.PlaybackSnapshot) {
        guard !track.path.isEmpty else {
            guard !shown.path.isEmpty else { return }
            reading?.cancel()
            (shown, state) = (BarTrack(), .Stopped)
            center.nowPlayingInfo = nil
            center.playbackState = .stopped
            return
        }
        let position = playback.seconds(playback.position), length = playback.seconds(playback.total), playing = playback.state == .Playing
        let passed = state == .Playing ? (ContinuousClock.now - told.at) / .seconds(1) : 0
        guard track != shown || playback.state != state || length != self.length || abs(told.position + passed - position) >= 1 else { return }
        var info = center.nowPlayingInfo ?? [:]
        if track.path != shown.path {
            info[MPMediaItemPropertyArtwork] = nil
            readCover(track.path)
        }
        info[MPMediaItemPropertyTitle] = track.title
        info[MPMediaItemPropertyArtist] = track.artist
        info[MPMediaItemPropertyAlbumTitle] = track.album
        info[MPMediaItemPropertyPlaybackDuration] = length
        info[MPNowPlayingInfoPropertyElapsedPlaybackTime] = position
        info[MPNowPlayingInfoPropertyPlaybackRate] = playing ? 1.0 : 0.0
        info[MPNowPlayingInfoPropertyMediaType] = MPNowPlayingInfoMediaType.audio.rawValue
        center.nowPlayingInfo = info
        center.playbackState = playing ? .playing : playback.state == .Paused ? .paused : .stopped
        (shown, state, self.length, told) = (track, playback.state, length, (position, .now))
    }

    private func readCover(_ path: String) {
        reading?.cancel()
        reading = Task {
            guard let image = await artwork.image(.track(path)), !Task.isCancelled else { return }
            center.nowPlayingInfo?[MPMediaItemPropertyArtwork] = Self.cover(image)
        }
    }

    /// macOS asks for the picture on a thread of its own.
    private nonisolated static func cover(_ image: CGImage) -> MPMediaItemArtwork {
        let size = NSSize(width: image.width, height: image.height)
        return MPMediaItemArtwork(boundsSize: size) { _ in NSImage(cgImage: image, size: size) }
    }
}
