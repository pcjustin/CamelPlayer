// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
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

    /// The server's list of tracks behind it.
    var smart: Server.SmartList? {
        switch self {
        case .added: .RecentlyAdded
        case .mostPlayed: .MostPlayed
        case .recentlyPlayed: .RecentlyPlayed
        case .favorites: .Favorites
        case .neverPlayed: .NeverPlayed
        default: nil
        }
    }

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

/// An artist or a composer by name.
struct Person: Equatable {
    var name: String
    var composer = false
}

enum Page: Equatable {
    case tag(PageTag)
    case album(Int64, title: String)
    case person(Person)
    case search(String)
    case playlist(Int64)
    /// The whole lists behind a page's View all.
    case tracks(of: Person)
    case albums(of: Person, guest: Bool)
    case genre(String), year(String)
    case folder(Int64)
    case recentlyPlayed, recentlyAdded
    case listening
    case played(PlayedList, ListeningChoice)

    var album: Int64? { if case .album(let id, _) = self { id } else { nil } }
}

/// The page shown and those Back returns to: choosing a page in the navigation pane starts afresh, opening an album, an
/// artist or a search goes over the page it was opened from.
struct Trail: Equatable {
    private struct Covered: Equatable {
        let page: Page
        let offset: CGFloat
    }

    private(set) var page = Page.tag(.home)
    private var covered: [Covered] = []

    var canGoBack: Bool { !covered.isEmpty }

    /// The page marked in the navigation pane; none while another lies over it, but Listening is part of Home and a folder
    /// of Folders.
    var selected: PageTag? {
        switch page {
        case .tag(let tag): tag
        case .listening: .home
        case .folder: .folders
        default: nil
        }
    }

    mutating func choose(_ next: Page) {
        page = next
        covered = []
    }

    /// `offset` is how far the page left is scrolled.
    mutating func open(_ next: Page, leaving offset: CGFloat = 0) {
        guard next != page else { return }
        covered.append(Covered(page: page, offset: offset))
        page = next
    }

    /// Gives how far the page returned to was scrolled.
    @discardableResult
    mutating func goBack() -> CGFloat {
        guard let last = covered.popLast() else { return 0 }
        page = last.page
        return last.offset
    }

    var albums: [Int64] { (covered.map(\.page) + [page]).compactMap(\.album) }

    /// Leaves out the pages of albums that are no more, and gives how far the page returned to was scrolled.
    @discardableResult
    mutating func forget(_ gone: [Int64]) -> CGFloat? {
        func lost(_ page: Page) -> Bool { page.album.map(gone.contains) == true }
        covered.removeAll { lost($0.page) }
        guard lost(page) else { return nil }
        if canGoBack { return goBack() }
        choose(.tag(.albums))
        return 0
    }
}
