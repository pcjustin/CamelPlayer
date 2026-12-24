// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import SwiftUI

/// What a card of the Listening page adds up, in local days.
enum Period: String, CaseIterable {
    case today, week, month, year, allTime

    /// The .resw key of its name.
    var title: String { "Home_" + rawValue.prefix(1).uppercased() + rawValue.dropFirst() + ".Text" }

    /// Where it starts, none for all time, and the stretch of days or months its chart covers: today shows the last 7
    /// days, this week and month their days, this year its months, and all time its months since the first play.
    struct Span: Equatable {
        var from: Date?
        var first: Date, last: Date
        var months = false
    }

    static let calendar: Calendar = {
        var calendar = Calendar(identifier: .gregorian)
        calendar.firstWeekday = 2
        return calendar
    }()

    func span(_ now: Date = .now, _ calendar: Calendar = Period.calendar) -> Span {
        func start(_ unit: Calendar.Component) -> Date { calendar.dateInterval(of: unit, for: now)!.start }
        func after(_ days: Int, _ date: Date) -> Date { calendar.date(byAdding: .day, value: days, to: date)! }
        let today = start(.day), month = start(.month), year = start(.year)
        switch self {
        case .today: return Span(from: today, first: after(-6, today), last: today)
        case .week:
            let monday = calendar.date(from: calendar.dateComponents([.yearForWeekOfYear, .weekOfYear], from: now))!
            return Span(from: monday, first: monday, last: after(6, monday))
        case .month: return Span(from: month, first: month, last: after(-1, calendar.date(byAdding: .month, value: 1, to: month)!))
        case .year: return Span(from: year, first: year, last: calendar.date(byAdding: .month, value: 11, to: year)!, months: true)
        case .allTime: return Span(first: year, last: month, months: true)
        }
    }

    var query: Server.PlayStatisticsQuery {
        var query = Server.PlayStatisticsQuery()
        if let from = span().from { query.period.fromMs = .init(Int64(from.timeIntervalSince1970 * 1000)) }
        return query
    }
}

/// The lists under the chart, each with a whole one behind its View all.
enum PlayedList: String {
    case topAlbums, topArtists, topTracks, history

    var title: String { self == .history ? "Home_HistoryTitle" : "Home_T" + rawValue.dropFirst() + ".Text" }

    /// The names over a list's columns: a play's date and the time heard, or what the tracks are ranked by.
    func columns(byTime: Bool) -> [String] {
        ["Library_SortTitle", "Library_SortArtist", self == .history ? "Home_DatePlayedColumn" : "Library_SortAlbum",
         self == .history || byTime ? "Home_ListenedColumn" : "Home_PlaysColumn"]
    }
}

/// The Listening page's choices, kept while the app runs.
struct ListeningChoice: Equatable {
    var period = Period.month
    var byTime = false
}

/// A day or a month of the chart.
struct Bar: Equatable {
    /// YYYY-MM-DD, its first day.
    let day: String
    var ms: Int64 = 0, plays: Int64 = 0

    /// Every day or month of the stretch, those without a play too.
    static func all(_ buckets: [Bar], _ span: Period.Span, _ calendar: Calendar = Period.calendar) -> [Bar] {
        guard let earliest = buckets.first else { return [] }
        let known = Dictionary(buckets.map { ($0.day, $0) }) { first, _ in first }
        var first = span.first
        if span.from == nil {
            let parts = earliest.day.split(separator: "-").compactMap { Int($0) }
            if parts.count == 3 { first = calendar.date(from: DateComponents(year: parts[0], month: parts[1], day: 1)) ?? first }
        }
        var bars: [Bar] = []
        while bars.count < 2000, let date = calendar.date(byAdding: span.months ? .month : .day, value: bars.count, to: first),
              date <= span.last {
            let part = calendar.dateComponents([.year, .month, .day], from: date)
            let day = String(format: "%04d-%02d-%02d", part.year!, part.month!, part.day!)
            bars.append(known[day] ?? Bar(day: day))
        }
        return bars
    }

    /// Which bars have their date under them, and where it starts: every one when they fit, otherwise every few.
    static func ticks(_ count: Int, slot: CGFloat, label: CGFloat, width: CGFloat, months: Bool) -> [(bar: Int, x: CGFloat)] {
        let room = label + 12
        let every = (months ? [1, 2, 3, 6, 12] : [1, 2, 7, 14, 28, 91, 182, 364]).first { slot * CGFloat($0) >= room }
            ?? Int((room / slot).rounded(.up))
        var ticks: [(Int, CGFloat)] = [], end: CGFloat = 0
        for bar in stride(from: 0, to: count, by: every) {
            let x = min(max(0, slot * (CGFloat(bar) + 0.5) - label / 2), max(0, width - label))
            // One pushed in from the chart's edge can reach the next, which then stays out.
            if x < end { continue }
            ticks.append((bar, x))
            end = x + label + 8
        }
        return ticks
    }
}

extension Words {
    /// Minutes under an hour, then hours and minutes, never days.
    func listeningTime(_ ms: Int64) -> String {
        func number(_ value: Int64) -> String { value.formatted(.number.locale(Locale(identifier: "en_US"))) }
        let minutes = ms / 60_000
        return minutes < 60 ? self("Home_Minutes", number(minutes)) : self("Home_HoursMinutes", number(minutes / 60), number(minutes % 60))
    }

    func plays(_ count: Int64) -> String { counted("Home_Plays", Int(count)) }

    /// A ranking's rows; one heard but never long enough to count as a play is left out of those by plays.
    func rows(_ list: PlayedList, _ found: Server.PlayStatistics, byTime: Bool) -> [Row] {
        func measured(_ plays: Int64, _ ms: Int64) -> String? {
            byTime ? ms > 0 ? listeningTime(ms) : nil : plays > 0 ? self.plays(plays) : nil
        }
        switch list {
        case .topAlbums: return found.albums.compactMap { album in
            measured(album.plays, album.listenedMs).map {
                Row(id: album.album, title: String(album.name), subtitle: String(album.artist), trailing: $0)
            }
        }
        case .topArtists: return found.artists.compactMap { artist in
            measured(artist.plays, artist.listenedMs).map { Row(value: String(artist.name), title: String(artist.name), trailing: $0) }
        }
        case .topTracks: return found.tracks.enumerated().compactMap { index, track in
            measured(track.plays, track.listenedMs).map {
                Row(id: track.track.file, value: String(track.path), title: played(track.title, track.name, track.path),
                    subtitle: String(track.artist), detail: String(track.album), trailing: $0, number: String(index + 1),
                    file: track.track.file, unavailable: !track.available)
            }
        }
        case .history: return found.history.map { play in
            Row(id: play.event, value: String(play.path), title: played(play.title, play.name, play.path), subtitle: String(play.artist),
                detail: started(play.startedMs, play.utcOffsetMinutes) + (play.zone.empty() ? "" : " · " + String(play.zone)),
                trailing: clock(play.heardMs), file: play.track.file, unavailable: !play.available)
        }
        }
    }

    private func played(_ title: std.string, _ name: std.string, _ path: std.string) -> String {
        title.empty() ? fileTitle(String(name.empty() ? path : name)) : String(title)
    }

    /// When a play started, on the clock of the place it played in.
    private func started(_ ms: Int64, _ offset: Int32) -> String {
        let date = Date(timeIntervalSince1970: Double(ms / 1000)), zone = TimeZone(secondsFromGMT: Int(offset) * 60) ?? .gmt
        return date.formatted(.verbatim(
            "\(year: .padded(4))-\(month: .twoDigits)-\(day: .twoDigits) \(hour: .twoDigits(clock: .twentyFourHour, hourCycle: .zeroBased)):\(minute: .twoDigits)",
            locale: Locale(identifier: "en_US_POSIX"), timeZone: zone, calendar: Calendar(identifier: .gregorian)))
    }
}

extension AppModel {
    /// The whole list behind a View all. The Server ranks at most 500, so a ranking is read whole.
    func played(_ list: PlayedList, _ choice: ListeningChoice) -> RowStore? {
        guard let link else { return nil }
        let words = words, query = Handed(value: choice.period.query)
        return RowStore { offset, limit, _ in
            var asked = query.value
            if list == .history {
                (asked.topLimit, asked.historyOffset, asked.historyLimit) = (1, Int64(offset), Int64(limit))
            } else {
                (asked.metric, asked.topLimit, asked.historyLimit) = (choice.byTime ? .ListeningTime : .Plays, 500, 0)
            }
            let sent = Handed(value: asked)
            let found = try await link.read { $0.playStatistics(sent.value, $1) }
            let rows = words.rows(list, found, byTime: choice.byTime)
            if list == .history { return RowPage(revision: 0, total: Int(found.historyTotal), rows: rows) }
            return RowPage(revision: 0, total: rows.count, rows: Array(rows.dropFirst(offset).prefix(limit)))
        }
    }
}

// MARK: - The page

struct ListeningPage: View {
    let model: AppModel
    @State private var sums: [Period: Sum] = [:]
    @State private var shown: Shown?
    @State private var revision: UInt64?
    @Environment(\.look) private var look

    private struct Sum: Equatable { let ms: Int64, plays: Int64 }

    private struct Shown: Equatable {
        let bars: [Bar], months: Bool, empty: Bool
        let albums: [Row], artists: [Row], tracks: [Row], history: [Row], plays: Int
    }

    var body: some View {
        let words = model.words
        ScrollView {
            VStack(alignment: .leading, spacing: 12) {
                PageTitle(text: words("Home_Listening.Text"))
                HStack(spacing: 12) { ForEach(Period.allCases, id: \.self, content: tile) }
                    .fixedSize(horizontal: false, vertical: true)
                Group { if let shown { ListeningChart(words: words, bars: shown.bars, months: shown.months) } else { Color.clear } }
                    .frame(height: 190 - 24).modifier(Tile())
                if let shown {
                    if shown.empty {
                        Text(words("Home_NoPlaysInPeriod.Text")).foregroundStyle(look.color(.textFillColorSecondary))
                    } else { lists(shown) }
                }
            }
            .padding(EdgeInsets(top: 0, leading: CardView.padding, bottom: 24, trailing: 16))
        }
        .padding(.leading, -CardView.padding)
        .task(id: model.listening) { await readPeriod() }
        .rereading(model, read)
    }

    private func tile(_ period: Period) -> some View {
        let words = model.words, on = model.listening.period == period, sum = sums[period]
        return Button { model.listening.period = period } label: {
            VStack(alignment: .leading, spacing: 0) {
                Text(words(period.title)).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                Text(sum.map { words.listeningTime($0.ms) } ?? " ").font(TextStyle.subtitle.font)
                Text(sum.map { words.plays($0.plays) } ?? " ").font(TextStyle.caption.font)
                Spacer(minLength: 0)
            }
            .frame(maxWidth: .infinity, alignment: .leading).modifier(Tile(chosen: on))
        }
        .buttonStyle(TileStyle()).accessibilityAddTraits(on ? .isSelected : [])
    }

    @ViewBuilder private func lists(_ shown: Shown) -> some View {
        let words = model.words
        HStack {
            Text(words("Home_MostPlayed.Text")).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            Spacer()
            MenuButton(style: FilledButtonStyle()) {
                [false, true].map { byTime in
                    MenuEntry(title: words(byTime ? "Home_ByTime" : "Home_ByPlays"), checked: byTime == model.listening.byTime) {
                        model.listening.byTime = byTime
                    }
                }
            } label: {
                HStack(spacing: 12) {
                    Text(words(metric))
                    Icon.chevronDown.text(size: 10).accessibilityHidden(true)
                }
                .frame(minWidth: 88)
            }
            .accessibilityLabel("\(words("Home_MetricCombo.AutomationProperties.Name")): \(words(metric))")
        }
        .padding(.top, 12)
        CardRow(model: model, title: words(PlayedList.topAlbums.title), style: .bodyStrong, cards: shown.albums, fitted: true) { all(.topAlbums) }
        header(.topArtists)
        ScrollView(.horizontal) {
            HStack(spacing: 8) { ForEach(shown.artists, id: \.value) { ArtistChip(model: model, row: $0) } }
        }
        .scrollIndicators(.never)
        header(.topTracks)
        tracks(shown.tracks, lead: nil) { $0.number }
        header(.history, words.counted("Home_History", shown.plays), .subtitle).padding(.top, 12)
        tracks(shown.history, lead: 200) { $0.detail }
    }

    private var metric: String { model.listening.byTime ? "Home_ByTime" : "Home_ByPlays" }

    private func header(_ list: PlayedList, _ title: String? = nil, _ style: TextStyle = .bodyStrong) -> some View {
        HStack {
            Text(title ?? model.words(list.title)).font(style.font).accessibilityAddTraits(.isHeader)
            Spacer()
            LinkButton(model.words("Home_ViewAll.Content")) { all(list) }
        }
    }

    private func all(_ list: PlayedList) { model.open(.played(list, model.listening)) }

    private func tracks(_ rows: [Row], lead: CGFloat?, _ text: @escaping (Row) -> String) -> some View {
        VStack(spacing: 0) {
            ForEach(Array(rows.enumerated()), id: \.offset) { _, row in
                Button { model.play(row) } label: {
                    HStack(spacing: 16) {
                        ZStack {
                            if row.unavailable {
                                Icon.warning.text(size: 14).foregroundStyle(look.color(.systemFillColorCaution))
                                    .accessibilityLabel(model.words("Home_UnavailableIcon.ToolTipService.ToolTip"))
                            }
                        }
                        .frame(width: 20)
                        Text(text(row)).lineLimit(2).multilineTextAlignment(.leading)
                            .frame(width: lead, alignment: .leading).frame(minWidth: 16, alignment: .leading)
                            .foregroundStyle(look.color(.textFillColorSecondary))
                        GeometryReader { room in
                            HStack(spacing: 16) {
                                Text(row.title).lineLimit(1).frame(width: max(0, room.size.width - 16) * 0.6, alignment: .leading)
                                Text(row.subtitle).lineLimit(1).foregroundStyle(look.color(.textFillColorSecondary))
                            }
                            .frame(maxHeight: .infinity)
                        }
                        Text(row.trailing).lineLimit(1).frame(minWidth: 72, alignment: .trailing)
                            .foregroundStyle(look.color(.textFillColorSecondary))
                    }
                    .padding(.horizontal, 16).frame(minHeight: 40)
                }
                .buttonStyle(SubtleButtonStyle())
                .help(row.unavailable ? model.words("Home_UnavailableIcon.ToolTipService.ToolTip") : "")
            }
        }
    }

    // MARK: Reading

    /// Again only once the library changed, as the sums read every play.
    private func read() async {
        guard let link = model.link,
              let now = try? await link.read({ $0.albums(.Added, false, .init(), 0, 1, .init(from: nil), $1) }).revision, now != revision
        else { return }
        for period in Period.allCases {
            var query = period.query
            (query.topLimit, query.historyLimit) = (1, 0)
            let sent = Handed(value: query)
            guard let sum = try? await link.read({ $0.playStatistics(sent.value, $1) }).overview else { return }
            sums[period] = Sum(ms: sum.listenedMs, plays: sum.plays)
        }
        if revision != nil { await readPeriod() }
        revision = now
    }

    private func readPeriod() async {
        guard let link = model.link else { return }
        let choice = model.listening, words = model.words, span = choice.period.span()
        var ranking = choice.period.query, chart = ranking
        (ranking.metric, ranking.topLimit, ranking.historyLimit) = (choice.byTime ? .ListeningTime : .Plays, 30, 10)
        if span.from != nil { chart.period.fromMs = .init(Int64(span.first.timeIntervalSince1970 * 1000)) }
        (chart.bucket, chart.topLimit, chart.historyLimit) = (span.months ? .Month : .Day, 1, 0)
        let sent = (Handed(value: ranking), Handed(value: chart))
        guard let ranked = try? await link.read({ $0.playStatistics(sent.0.value, $1) }),
              let charted = try? await link.read({ $0.playStatistics(sent.1.value, $1) }), !Task.isCancelled, choice == model.listening
        else { return }
        let buckets = charted.buckets.map { Bar(day: String($0.start), ms: $0.listenedMs, plays: $0.plays) }
        func rows(_ list: PlayedList) -> [Row] { words.rows(list, ranked, byTime: choice.byTime) }
        let albums = rows(.topAlbums).map { album in
            var row = album
            row.subtitle = [album.subtitle, album.trailing].filter { !$0.isEmpty }.joined(separator: " · ")
            return row
        }
        shown = Shown(bars: Bar.all(buckets, span), months: span.months,
                      empty: ranked.overview.plays == 0 && ranked.overview.listenedMs == 0, albums: albums,
                      artists: Array(rows(.topArtists).prefix(10)), tracks: Array(rows(.topTracks).prefix(10)),
                      history: rows(.history), plays: Int(ranked.historyTotal))
    }
}

extension AppModel {
    /// A track of the statistics, which may be gone.
    func play(_ row: Row) { if !row.unavailable, !row.value.isEmpty { queue(.QueueReplace, [row.value]) } }
}

/// A card's surface; a chosen one's wider edge takes from its padding, so its text stays put.
private struct Tile: ViewModifier {
    var chosen = false
    @Environment(\.look) private var look

    func body(content: Content) -> some View {
        let shape = RoundedRectangle(cornerRadius: Corner.overlay)
        content.padding(.horizontal, 16).padding(.vertical, 12)
            .background(look.color(.cardBackgroundFillColorDefault), in: shape)
            .overlay {
                shape.strokeBorder(look.color(chosen ? .accentFillColorDefault : .cardStrokeColorDefault), lineWidth: chosen ? 2 : 1)
            }
    }
}

private struct TileStyle: ButtonStyle {
    @Environment(\.look) private var look
    @State private var hovered = false

    func makeBody(configuration: Configuration) -> some View {
        let over: Paint = configuration.isPressed ? .subtleFillColorTertiary : hovered ? .subtleFillColorSecondary : .subtleFillColorTransparent
        configuration.label
            .overlay { RoundedRectangle(cornerRadius: Corner.overlay).fill(look.color(over)).allowsHitTesting(false) }
            .onHover { hovered = $0 }
    }
}

private struct ArtistChip: View {
    let model: AppModel
    let row: Row
    @Environment(\.look) private var look

    var body: some View {
        Button { if !row.value.isEmpty { model.open(row.value) } } label: {
            HStack(spacing: 8) {
                Icon.person.text(size: 14).accessibilityHidden(true)
                Text(row.title.isEmpty ? model.words("Library_Unknown") : row.title)
                Text(row.trailing).foregroundStyle(look.color(.textFillColorSecondary))
            }
            .padding(.horizontal, 12).frame(height: 32)
            .background(look.color(.controlFillColorSecondary), in: Capsule())
        }
        .buttonStyle(.plain)
        .overlay {
            PointerCatcher(menu: { row.value.isEmpty ? [] : model.personMenu(row, RowStore([row]), [0]) })
        }
    }
}

/// Listening time per day or month.
private struct ListeningChart: View {
    let words: Words
    let bars: [Bar]
    let months: Bool
    @Environment(\.look) private var look

    var body: some View {
        GeometryReader { room in
            if !bars.isEmpty {
                let width = room.size.width, height = room.size.height - 20, top: CGFloat = 20
                let most = max(1, bars.map(\.ms).max() ?? 1)
                // A few bars stay at their full width from the left instead of spreading across the chart.
                let slot = min(width / CGFloat(bars.count), 64), wide = max(slot * 0.7, 1)
                let label = DrawnLine(text(bars[bars.count - 1]), .caption, .black).width.rounded(.up)
                ZStack(alignment: .topLeading) {
                    caption(words.listeningTime(most))
                    ForEach([top, height - 0.5], id: \.self) { y in
                        look.color(.dividerStrokeColorDefault).frame(width: width, height: 1).offset(y: y - 0.5)
                    }
                    ForEach(Array(bars.enumerated()), id: \.element.day) { index, bar in
                        let high = bar.ms > 0 ? max(2, (height - top) * CGFloat(bar.ms) / CGFloat(most)) : 0
                        let said = [months ? text(bar) : bar.day, words.listeningTime(bar.ms), words.plays(bar.plays)].joined(separator: " · ")
                        VStack(spacing: 0) {
                            Spacer(minLength: 0)
                            RoundedRectangle(cornerRadius: 2).fill(look.color(.accentFillColorDefault)).frame(height: high)
                        }
                        .frame(width: wide, height: height - top)
                        .contentShape(Rectangle()).help(said).accessibilityElement().accessibilityLabel(said)
                        .offset(x: slot * (CGFloat(index) + 0.5) - wide / 2, y: top)
                    }
                    ForEach(Bar.ticks(bars.count, slot: slot, label: label, width: width, months: months), id: \.bar) { tick in
                        caption(text(bars[tick.bar])).fixedSize().offset(x: tick.x, y: height + 4).accessibilityHidden(true)
                    }
                }
            }
        }
    }

    private func caption(_ text: String) -> some View {
        Text(text).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
    }

    private func text(_ bar: Bar) -> String {
        if months { return String(bar.day.prefix(7)) }
        return bars[0].day.prefix(4) == bars[bars.count - 1].day.prefix(4) ? String(bar.day.suffix(5)) : bar.day
    }
}

// MARK: - Home's card

/// This month's listening, which opens the Listening page.
struct ListeningCard: View {
    struct Month: Equatable {
        let ms: Int64, plays: Int64
        let album: Row?
    }

    let model: AppModel
    let month: Month?
    @Environment(\.look) private var look
    @State private var cover: CGImage?

    var body: some View {
        let words = model.words
        VStack(alignment: .leading, spacing: 12) {
            Text(words("Home_Listening.Text")).font(TextStyle.subtitle.font).accessibilityAddTraits(.isHeader)
            Button { model.open(.listening) } label: {
                HStack(spacing: 16) {
                    if month?.album != nil {
                        ZStack {
                            look.color(.controlFillColorSecondary)
                            if let cover { Image(decorative: cover, scale: 1).resizable().scaledToFill() }
                        }
                        .frame(width: 56, height: 56).clipShape(RoundedRectangle(cornerRadius: 6))
                    }
                    VStack(alignment: .leading, spacing: 0) {
                        Text(words("Home_Month.Text")).font(TextStyle.caption.font).foregroundStyle(look.color(.textFillColorSecondary))
                        Text(month.map { words.listeningTime($0.ms) + " · " + words.plays($0.plays) } ?? " ").font(TextStyle.bodyStrong.font)
                        if let album = month?.album {
                            Text(words("Home_SummaryAlbum", album.title.isEmpty ? words("Library_Unknown") : album.title, album.subtitle))
                                .font(TextStyle.caption.font).lineLimit(1).foregroundStyle(look.color(.textFillColorSecondary))
                        }
                    }
                    Spacer(minLength: 0)
                    HStack(spacing: 8) {
                        Text(words("Home_ViewAll.Content"))
                        Icon.chevronRight.text(size: 12).accessibilityHidden(true)
                    }
                    .foregroundStyle(look.color(.accentTextFillColorPrimary))
                }
                .padding(.horizontal, 5).padding(.vertical, 6)
            }
            .buttonStyle(FilledButtonStyle())
        }
        .task(id: month?.album?.id) {
            guard let album = month?.album?.id, album > 0 else { return cover = nil }
            let found = await model.artwork.image(.album(album))
            if !Task.isCancelled { cover = found }
        }
    }
}
