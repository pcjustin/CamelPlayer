// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// Lyrics as they are shown: the lines of one stamp, such as a line and its translation, light up together.
struct Verses: Equatable {
    struct Verse: Equatable, Identifiable {
        let id: Int
        let ms: UInt32?
        var lines: [String]
    }

    var synced = false
    var all: [Verse] = []

    init() {}

    init(_ lyrics: Server.Lyrics) {
        synced = lyrics.synced
        for line in lyrics.lines {
            let ms = line.ms.value
            if synced, let last = all.last, last.ms == ms {
                all[all.count - 1].lines.append(String(line.text))
            } else {
                all.append(Verse(id: all.count, ms: ms, lines: [String(line.text)]))
            }
        }
    }

    /// The one being sung; none before the first.
    func lit(at seconds: Double) -> Int? {
        synced ? all.lastIndex { Double($0.ms ?? 0) <= max(0, seconds) * 1000 } : nil
    }
}

extension AppModel {
    var window: NSWindow? { NSApp.windows.first { $0.identifier?.rawValue.hasPrefix(CamelPlayerWindow.id) == true } }

    func showNowPlaying(_ state: ui.NowPlayingState) {
        let was = nowPlaying
        nowPlaying = state
        guard was != state, was == .FullScreen || state == .FullScreen, let window,
              window.styleMask.contains(.fullScreen) != (state == .FullScreen)
        else { return }
        window.toggleFullScreen(nil)
    }

    func toggleNowPlaying() { showNowPlaying(nowPlaying == .Closed ? .Open : .Closed) }
    func toggleFullScreen() { showNowPlaying(nowPlaying == .FullScreen ? .Open : .FullScreen) }

    /// Out of the full screen, then out of Now Playing; false when it is not shown.
    func leaveNowPlaying() -> Bool {
        guard let next = ui.afterEscape(nowPlaying).value else { return false }
        showNowPlaying(next)
        return true
    }
}

/// What is playing over the whole window, with its lyrics (docs/Plan.md §8.1).
struct NowPlayingView: View {
    let model: AppModel
    let showQueue: () -> Void
    @State private var verses = Verses()
    @State private var hasLyrics = false
    @State private var cover: CGImage?
    @State private var picture: CGImage?
    @State private var credit: AttributedString?
    @State private var kbps: UInt32?
    @State private var resting = false
    @State private var width: CGFloat = 0

    private struct Stir: Equatable {
        let count: Int
        let fullScreen: Bool
    }

    var body: some View {
        let look = Look(theme: .dark, accent: model.look.accent), fullScreen = model.nowPlaying == .FullScreen
        let layout = ui.nowPlayingLayout(model.settings.nowPlayingLyrics, hasLyrics, Double(width))
        VStack(spacing: 12) {
            HStack(spacing: 32) {
                if layout != .LyricsOnly { details.frame(maxWidth: .infinity) }
                if layout != .Details { LyricsView(model: model, verses: verses).frame(maxWidth: .infinity) }
            }
            .frame(maxHeight: .infinity)
            HStack(alignment: .bottom, spacing: 16) {
                if let credit, layout == .Details {
                    Text(credit).font(TextStyle.caption.font).foregroundStyle(look.color(.nowPlayingSecondaryText))
                }
                Spacer(minLength: 0)
                controls.opacity(resting ? 0 : 1).allowsHitTesting(!resting)
            }
        }
        .padding(EdgeInsets(top: 24, leading: 32, bottom: 16, trailing: 32))
        .background { backdrop(ui.nowPlayingBackdrop(layout, picture != nil) == .ArtistPicture ? picture : cover, look) }
        .foregroundStyle(look.color(.nowPlayingText))
        .environment(\.look, look)
        .environment(\.colorScheme, .dark)
        .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { width = $0 }
        .accessibilityElement(children: .contain)
        .accessibilityLabel(model.words("NowPlaying_View.AutomationProperties.Name"))
        .task(id: model.track.path) { await readTrack() }
        .task(id: leadArtist) { await readArtist() }
        .task(id: Stir(count: model.stirs, fullScreen: fullScreen)) {
            resting = false
            guard fullScreen, (try? await Task.sleep(for: .seconds(3))) != nil else { return }
            resting = true
            NSCursor.setHiddenUntilMouseMoves(true)
        }
    }

    /// Blurred and darkened, as Windows' acrylic with its tint and scrim makes it.
    private func backdrop(_ image: CGImage?, _ look: Look) -> some View {
        look.color(.nowPlayingBackground)
            .overlay { if let image { Image(decorative: image, scale: 1).resizable().scaledToFill().blur(radius: 60, opaque: true) } }
            .overlay { Color.black.opacity(0.5) }
            .overlay { look.color(.nowPlayingScrim) }
            .clipped()
    }

    // MARK: The track

    private var details: some View {
        VStack(spacing: MainWindowSize.NowPlayingDetails.rowSpacing) {
            ZStack {
                if let cover { Image(decorative: cover, scale: 1).resizable().interpolation(.high).scaledToFit() } else {
                    Icon.album.text(size: 96).opacity(0.4).accessibilityHidden(true)
                }
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            TrackText(model: model, kbps: kbps)
            UpNext(model: model, showQueue: showQueue)
        }
    }

    private var controls: some View {
        let words = model.words, on = hasLyrics && model.settings.nowPlayingLyrics, full = model.nowPlaying == .FullScreen
        return HStack(spacing: MainWindowSize.NowPlayingControls.spacing) {
            Button { model.change { $0.nowPlayingLyrics.toggle() } } label: {
                HStack(spacing: 8) {
                    Icon.textFont.text(size: 16)
                    Text(words(hasLyrics ? "NowPlaying_Lyrics" : "NowPlaying_NoLyrics"))
                }
            }
            .buttonStyle(FilledButtonStyle(accent: on)).disabled(!hasLyrics)
            .help(hasLyrics ? words(on ? "NowPlaying_HideLyrics" : "NowPlaying_ShowLyrics") : "")
            .accessibilityAddTraits(on ? .isSelected : [])
            Button { model.toggleFullScreen() } label: {
                HStack(spacing: 8) {
                    (full ? Icon.fullScreenMinimize : .fullScreenMaximize).text(size: 16)
                    Text(words(full ? "NowPlaying_LeaveFullScreen" : "NowPlaying_FullScreen"))
                }
            }
            .buttonStyle(FilledButtonStyle())
            .help(words(full ? "NowPlaying_LeaveFullScreenTip" : "NowPlaying_FullScreenTip"))
        }
    }

    // MARK: Reading

    private func readTrack() async {
        let path = model.track.path
        (verses, kbps) = (Verses(), nil)
        guard !path.isEmpty, let link = model.link else {
            (cover, hasLyrics) = (nil, false)
            return
        }
        cover = model.artwork.last(.cover(path)) ?? model.artwork.last(.track(path))
        async let image = model.artwork.image(.cover(path))
        let read = try? await link.read { bridge, _ in bridge.lyrics(std.string(path)) }
        guard !Task.isCancelled else { return }
        verses = read.map(Verses.init) ?? Verses()
        hasLyrics = !verses.all.isEmpty
        let found = await image
        guard !Task.isCancelled else { return }
        cover = found
        let details = try? await link.read { bridge, _ in bridge.fileDetails(std.string(path)) }
        if !Task.isCancelled, let rate = details?.bitrateKbps, rate > 0 { kbps = rate }
    }

    private var leadArtist: String { model.credit.first { $0.opens }?.text ?? "" }

    private func readArtist() async {
        let name = leadArtist
        (picture, credit) = (nil, nil)
        guard !name.isEmpty, let link = model.link,
              let about = try? await link.read({ $0.artistPicture(std.string(name), false, $1) }), about.chosen || about.found
        else { return }
        let found = await model.artwork.image(.artist(name))
        if !Task.isCancelled { (picture, credit) = (found, pictureCredit(about, model.words)) }
    }
}

/// The title over the artists, the album and what the file is.
private struct TrackText: View {
    let model: AppModel
    let kbps: UInt32?
    @Environment(\.look) private var look
    @State private var pathShown = false

    var body: some View {
        let track = model.track, words = model.words, playback = model.shown.playback
        VStack(spacing: 4) {
            Text(track.path.isEmpty ? words("NoFile") : track.title).font(TextStyle.title.font).multilineTextAlignment(.center).lineLimit(2)
                .accessibilityAddTraits(.isHeader)
            Credits(model: model, paint: .nowPlayingSecondaryText).font(.system(size: 20))
            if !track.album.isEmpty {
                TextLink(text: track.album, paint: .nowPlayingSecondaryText) { model.openPlayingAlbum() }.help(track.album)
            }
            if let format = playback.format.value, let source = playback.source.value {
                HStack(spacing: 8) {
                    let rate = kbps.map { Bridge.Kbps($0) } ?? Bridge.Kbps()
                    Text(String(Bridge.playingFormat(format, source, rate))).font(TextStyle.bodyStrong.font)
                        .foregroundStyle(look.color(.nowPlayingSecondaryText))
                    if let path = SignalPath(model.shown, words) { lamp(path) }
                }
                .padding(.top, 8)
            }
        }
        .frame(maxWidth: 900)
    }

    @ViewBuilder private func lamp(_ path: SignalPath) -> some View {
        Button { pathShown.toggle() } label: {
            HStack(spacing: 6) {
                Circle().fill(look.color(path.state.color)).frame(width: 8, height: 8)
                Text(path.verdict).font(.system(size: TextStyle.caption.size, weight: .semibold))
            }
            .modifier(Badge())
        }
        .buttonStyle(PlainPressStyle()).help(model.words("SignalPath_Lamp.ToolTipService.ToolTip")).accessibilityLabel(path.verdict)
        .popover(isPresented: $pathShown, arrowEdge: .top) { SignalPathPanel(path: path, words: model.words).popped(model.look) }
        if path.lossy { Text(model.words("Badge_Lossy.Text")).font(TextStyle.caption.font).modifier(Badge()) }
    }

    private struct Badge: ViewModifier {
        @Environment(\.look) private var look

        func body(content: Content) -> some View {
            content.padding(.horizontal, 10).frame(height: 32).background(look.color(.nowPlayingBadge), in: Capsule())
                .overlay { Capsule().strokeBorder(look.color(.nowPlayingBadgeStroke)) }
        }
    }
}

/// The track that follows, which shows the queue.
private struct UpNext: View {
    let model: AppModel
    let showQueue: () -> Void
    @Environment(\.look) private var look
    @State private var cover: CGImage?

    var body: some View {
        if let next = ui.upNext(model.shown.queue).value {
            let words = model.words, path = String(Bridge.pathOf(next)), artist = String(next.artist)
            let title = next.title.empty() ? fileTitle(path) : String(next.title)
            Button(action: showQueue) {
                HStack(spacing: 12) {
                    ZStack {
                        Icon.album.text(size: 20).opacity(0.4)
                        if let cover { Image(decorative: cover, scale: 1).resizable().scaledToFit() }
                    }
                    .frame(width: MainWindowSize.UpNextCover.width, height: MainWindowSize.UpNextCover.height)
                    VStack(alignment: .leading, spacing: 0) {
                        Text(words("NowPlaying_UpNext.Text")).font(TextStyle.caption.font).foregroundStyle(look.color(.nowPlayingSecondaryText))
                        Text(title).font(TextStyle.bodyStrong.font).lineLimit(1)
                        if !artist.isEmpty {
                            Text(artist).font(TextStyle.caption.font).lineLimit(1).foregroundStyle(look.color(.nowPlayingSecondaryText))
                        }
                    }
                    .frame(maxWidth: 420, alignment: .leading).fixedSize(horizontal: true, vertical: false)
                }
                .padding(MainWindowSize.UpNextButton.padding)
            }
            .buttonStyle(SubtleButtonStyle()).help(words("NowPlaying_ShowQueue"))
            .accessibilityLabel(words("NowPlaying_UpNextName", artist.isEmpty ? title : "\(title), \(artist)"))
            .task(id: path) {
                cover = model.artwork.last(.track(path))
                let found = await model.artwork.image(.track(path))
                if !Task.isCancelled { cover = found }
            }
        }
    }
}

/// Follows what is heard, except for a few seconds after it was scrolled by hand; a click on a synced line plays from it.
private struct LyricsView: View {
    let model: AppModel
    let verses: Verses
    @State private var lit: Int?
    @State private var centered = false
    @State private var scrolledAt: ContinuousClock.Instant?

    var body: some View {
        GeometryReader { room in
            ScrollViewReader { scroller in
                ScrollView {
                    VStack(spacing: MainWindowSize.LyricsLines.spacing) {
                        ForEach(verses.all) { verse in
                            if let ms = verse.ms {
                                Button { play(from: ms) } label: { lines(verse) }.buttonStyle(.plain)
                                    .opacity(verse.id == lit ? 1 : 0.6)
                                    .accessibilityAddTraits(verse.id == lit ? .isSelected : [])
                            } else { lines(verse).opacity(0.9) }
                        }
                    }
                    .frame(maxWidth: MainWindowSize.LyricsLines.maxWidth)
                    .padding(.vertical, verses.synced ? room.size.height / 2 : 0)
                    .padding(.horizontal, 32)
                    .frame(maxWidth: .infinity, minHeight: room.size.height)
                    .background(ScrolledByHand { (scrolledAt, centered) = (.now, false) })
                }
                .scrollIndicators(.never)
                .onChange(of: model.time.position, initial: true) { follow(scroller) }
                .onChange(of: verses) {
                    (lit, centered, scrolledAt) = (nil, false, nil)
                    if let first = verses.all.first { scroller.scrollTo(first.id, anchor: verses.synced ? .center : .top) }
                    follow(scroller)
                }
                .onChange(of: room.size) {
                    centered = false
                    follow(scroller)
                }
            }
        }
    }

    private func lines(_ verse: Verses.Verse) -> some View {
        VStack(spacing: MainWindowSize.LyricsLines.spacing) {
            ForEach(Array(verse.lines.enumerated()), id: \.offset) { _, line in
                Text(line).font((verses.synced ? TextStyle.title : .subtitle).font).multilineTextAlignment(.center)
            }
        }
        .contentShape(Rectangle())
    }

    private func play(from ms: UInt32) {
        model.seek(to: Double(ms) / 1000)
        (scrolledAt, centered) = (nil, false)
    }

    private func follow(_ scroller: ScrollViewProxy) {
        let now = verses.lit(at: model.time.position)
        if now != lit { (lit, centered) = (now, false) }
        guard let now, !centered, scrolledAt.map({ .now - $0 >= .seconds(3) }) ?? true else { return }
        centered = true
        // Once the lines are laid out.
        DispatchQueue.main.async { withAnimation(.easeInOut(duration: 0.3)) { scroller.scrollTo(now, anchor: .center) } }
    }
}

/// Tells of the user's own scrolling of the view it lies in, not of the app's.
private struct ScrolledByHand: NSViewRepresentable {
    let heard: () -> Void

    func makeNSView(context: Context) -> Ear { Ear() }
    func updateNSView(_ view: Ear, context: Context) { view.heard = heard }

    final class Ear: NSView {
        var heard: (() -> Void)?

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            NotificationCenter.default.removeObserver(self)
            guard window != nil, let scroll = enclosingScrollView else { return }
            NotificationCenter.default.addObserver(self, selector: #selector(scrolled), name: NSScrollView.didLiveScrollNotification, object: scroll)
        }

        @objc private func scrolled() { heard?() }
    }
}
