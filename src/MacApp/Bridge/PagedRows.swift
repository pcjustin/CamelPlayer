// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import Foundation

struct RowPage<Row: Sendable>: Sendable {
    var revision: UInt64
    var total: Int
    var rows: [Row]
}

/// A listing of the library for a long list: any row may be asked for, and the pages missing are fetched once the pass
/// that asked is over. All come from one library revision; one from a newer revision replaces them.
/// The Windows window's PagedListing and LibraryCollection, with rows ready to show.
@MainActor
final class PagedRows<Row: Sendable> {
    typealias Fetch = @Sendable (_ offset: Int, _ limit: Int, _ revision: UInt64?) async throws -> RowPage<Row>

    private(set) var total = 0
    private(set) var revision: UInt64?
    /// The rows that arrived, or nothing when the whole listing is another: its size and every row are to be read again.
    var arrived: ((Range<Int>?) -> Void)?

    private let pageSize: Int
    private let maxPages: Int
    private let retryDelay: Duration
    private let fetch: Fetch
    private var pages: [Int: [Row]] = [:]
    private var order: [Int] = [] // most recently read last
    private var wanted: Set<Int> = []
    private var inFlight: [Int: Task<Void, Never>] = [:]
    private var attempts: [Int: Int] = [:]
    private var scheduled = false
    private var refreshing: Task<Void, Never>?

    init(pageSize: Int = 100, maxPages: Int = 64, retryDelay: Duration = .seconds(1), fetch: @escaping Fetch) {
        self.pageSize = pageSize
        self.maxPages = maxPages
        self.retryDelay = retryDelay
        self.fetch = fetch
    }

    deinit {
        refreshing?.cancel()
        for task in inFlight.values { task.cancel() }
    }

    /// The row, or nothing with its page on the way.
    subscript(index: Int) -> Row? {
        guard index >= 0, index < total else { return nil }
        let page = index / pageSize
        if let rows = pages[page] {
            touch(page)
            let offset = index - page * pageSize
            return offset < rows.count ? rows[offset] : nil
        }
        if inFlight[page] == nil, attempts[page, default: 0] <= 3 {
            wanted.insert(page)
            schedule()
        }
        return nil
    }

    /// The row where its page is here.
    func held(_ index: Int) -> Row? {
        guard let rows = pages[index / pageSize], rows.indices.contains(index % pageSize) else { return nil }
        return rows[index % pageSize]
    }

    /// Reads the first page at whatever revision the library has now: the start, and after the library changed.
    func refresh() {
        guard refreshing == nil else { return }
        refreshing = Task { [weak self, fetch, pageSize] in
            let answer = try? await fetch(0, pageSize, nil)
            guard let self, !Task.isCancelled else { return }
            self.refreshing = nil
            if let answer {
                if answer.revision != self.revision {
                    self.take(0, answer)
                } else if !self.attempts.isEmpty { // it answers again: the pages given up on are asked for once more
                    self.attempts.removeAll()
                    self.arrived?(0..<self.total)
                }
            } else {
                try? await Task.sleep(for: self.retryDelay)
                self.refresh()
            }
        }
    }

    private func schedule() {
        guard !scheduled else { return }
        scheduled = true
        Task { [weak self] in self?.fetchWanted() }
    }

    private func fetchWanted() {
        scheduled = false
        let pages = wanted
        wanted.removeAll()
        for page in pages {
            let revision = revision
            inFlight[page] = Task { [weak self, fetch, pageSize] in
                let answer: Result<RowPage<Row>, Error>
                do { answer = .success(try await fetch(page * pageSize, pageSize, revision)) } catch { answer = .failure(error) }
                guard let self, !Task.isCancelled else { return }
                self.inFlight[page] = nil
                switch answer {
                case .success(let rows): self.take(page, rows)
                case .failure(ServerFault.changed): self.refresh()
                case .failure: await self.retry(page)
                }
            }
        }
    }

    private func take(_ page: Int, _ answer: RowPage<Row>) {
        if let revision, answer.revision < revision { return }
        let another = revision != answer.revision
        if another {
            for task in inFlight.values { task.cancel() }
            inFlight.removeAll()
            pages.removeAll()
            order.removeAll()
            wanted.removeAll()
            attempts.removeAll()
            revision = answer.revision
            total = answer.total
        }
        pages[page] = answer.rows
        touch(page)
        if order.count > maxPages { pages[order.removeFirst()] = nil }
        arrived?(another ? nil : page * pageSize..<min(total, (page + 1) * pageSize))
    }

    /// The list does not ask for a row it was refused, so it is told the rows arrived and asks again; a few times for one
    /// revision.
    private func retry(_ page: Int) async {
        attempts[page, default: 0] += 1
        let revision = revision
        try? await Task.sleep(for: retryDelay)
        guard revision == self.revision, pages[page] == nil else { return }
        arrived?(page * pageSize..<min(total, (page + 1) * pageSize))
    }

    private func touch(_ page: Int) {
        if order.last == page { return }
        order.removeAll { $0 == page }
        order.append(page)
    }
}
