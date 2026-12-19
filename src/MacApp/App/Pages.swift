// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Foundation

/// The navigation pane's pages, under the Windows app's tags.
enum PageTag: String, CaseIterable {
    case home, albums, artists, composers, genres, years, tracks, folders, playlists
    case added = "smart:added"
    case mostPlayed = "smart:mostPlayed"
    case recentlyPlayed = "smart:recentlyPlayed"
    case favorites = "smart:favorites"
    case favoriteAlbums = "smart:favoriteAlbums"
    case favoriteArtists = "smart:favoriteArtists"
    case neverPlayed = "smart:neverPlayed"
    case health = "smart:health"

    static let library: [PageTag] = [.home, .albums, .artists, .composers, .genres, .years, .tracks, .folders]
    static let smart: [PageTag] = [
        .added, .mostPlayed, .recentlyPlayed, .favorites, .favoriteAlbums, .favoriteArtists, .neverPlayed, .health,
    ]

    /// The .resw key of its name.
    var title: String {
        let name = rawValue.replacingOccurrences(of: "smart:", with: "")
        return "Nav_" + (Self.smart.contains(self) ? "Smart" : "") + name.prefix(1).uppercased() + name.dropFirst() + ".Content"
    }

    var icon: Icon {
        switch self {
        case .home: .home
        case .albums: .library
        case .artists: .people
        case .composers: .edit
        case .genres: .tag
        case .years: .calendarLtr
        case .tracks: .list
        case .folders: .folder
        case .playlists: .musicNote1
        case .added: .add
        case .mostPlayed: .musicNote2
        case .recentlyPlayed: .history
        case .favorites: .heartFilled
        case .favoriteAlbums: .album
        case .favoriteArtists: .person
        case .neverPlayed: .flag
        case .health: .heartPulse
        }
    }
}

enum Page: Equatable {
    case tag(PageTag)
    case album(Int64, title: String)
    case artist(String)
    case search(String)
}

/// The page shown and those Back returns to: choosing a page in the navigation pane starts afresh, opening an album, an
/// artist or a search goes over the page it was opened from.
struct Trail: Equatable {
    private(set) var page = Page.tag(.home)
    private(set) var covered: [Page] = []

    var canGoBack: Bool { !covered.isEmpty }

    /// The page marked in the navigation pane; none while another lies over it.
    var selected: PageTag? {
        if case .tag(let tag) = page { tag } else { nil }
    }

    mutating func choose(_ tag: PageTag) {
        page = .tag(tag)
        covered = []
    }

    mutating func open(_ next: Page) {
        guard next != page else { return }
        covered.append(page)
        page = next
    }

    mutating func goBack() {
        if let last = covered.popLast() { page = last }
    }
}
