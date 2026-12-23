// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import CamelServer
import XCTest

@MainActor
func eventually(_ what: String, _ holds: () -> Bool) async throws {
    for _ in 0..<500 where !holds() { try await Task.sleep(for: .milliseconds(10)) }
    XCTAssertTrue(holds(), what)
}

@MainActor
final class ServerLinkTests: XCTestCase {
    private var folder = URL(fileURLWithPath: "/")

    override func setUp() async throws {
        folder = FileManager.default.temporaryDirectory.appending(path: "camel-bridge-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        setenv("CAMELPLAYER_DATA", folder.path, 1)
    }

    override func tearDown() async throws {
        unsetenv("CAMELPLAYER_DATA")
        try FileManager.default.removeItem(at: folder)
    }

    func testACommandComesBackAsASnapshotOnTheMainActor() async throws {
        let link = try await ServerLink.open()
        var shuffled = false
        link.changed = { [unowned link] in shuffled = link.snapshot.queue.shuffle }
        var command = Server.Command()
        command.kind = .SetShuffle
        command.shuffle = .init(true)
        var stamp: Server.CommandStamp?
        link.submit(command) { stamp = $0 }
        try await eventually("the snapshot after the command") { shuffled }
        XCTAssertGreaterThanOrEqual(link.snapshot.command.id, try XCTUnwrap(stamp).id)
        await link.close()
    }

    func testAReadGivesItsValueOrThrowsItsFault() async throws {
        let link = try await ServerLink.open()
        let page = try await link.read { $0.trackRows(.Title, false, .init(), 0, 100, .init(from: nil), $1) }
        XCTAssertEqual(page.total, 0)
        do {
            let another = page.revision + 1
            _ = try await link.read { $0.trackRows(.Title, false, .init(), 0, 100, .init(from: another), $1) }
            XCTFail("a page of another revision")
        } catch { XCTAssertEqual(error as? ServerFault, .changed) }
        let read = Task {
            withUnsafeCurrentTask { $0?.cancel() }
            return try await link.read { $0.trackRows(.Title, false, .init(), 0, 100, .init(from: nil), $1) }.total
        }
        do {
            _ = try await read.value
            XCTFail("a cancelled read")
        } catch { XCTAssertEqual(error as? ServerFault, .cancelled) }
        await link.close()
    }

    func testDataOfANewerCamelPlayerIsAFaultAndIsLeftAsItIs() async throws {
        let file = folder.appending(path: "settings.json")
        let newer = Data(#"{"schema": 9999}"#.utf8)
        try newer.write(to: file)
        do {
            _ = try await ServerLink.open()
            XCTFail("opened a newer CamelPlayer's data")
        } catch ServerFault.newer(let detail) { XCTAssertFalse(detail.isEmpty) }
        XCTAssertEqual(try Data(contentsOf: file), newer)
    }
}

/// A library of `total` rows, each its own index, that counts what is asked of it.
private actor FakeLibrary {
    var revision: UInt64 = 1, total = 250, asked: [Int] = [], failures = 0

    func change(total: Int) { (revision, self.total) = (revision + 1, total) }
    func fail(times: Int) { failures = times }
    func page(_ offset: Int, _ limit: Int, _ expected: UInt64?) throws -> RowPage<Int> {
        if let expected, expected != revision { throw ServerFault.changed }
        asked.append(offset)
        if failures > 0 {
            failures -= 1
            throw ServerFault.other("busy")
        }
        return RowPage(revision: revision, total: total, rows: Array(offset..<min(total, offset + limit)))
    }
}

@MainActor
final class PagedRowsTests: XCTestCase {
    private let library = FakeLibrary()

    private func listing(maxPages: Int = 64) async throws -> PagedRows<Int> {
        let library = library
        let rows = PagedRows<Int>(maxPages: maxPages, retryDelay: .milliseconds(10)) { try await library.page($0, $1, $2) }
        rows.refresh()
        try await eventually("the first page") { rows.revision != nil }
        return rows
    }

    func testAMissingRowBringsItsPageOnce() async throws {
        let rows = try await listing()
        XCTAssertEqual(rows.total, 250)
        XCTAssertEqual(rows[99], 99)
        XCTAssertNil(rows[250])
        XCTAssertNil(rows[-1])
        XCTAssertNil(rows[240])
        XCTAssertNil(rows[201])
        var told: Range<Int>?
        rows.arrived = { told = $0 }
        try await eventually("the last page") { rows[240] == 240 }
        XCTAssertEqual(told, 200..<250)
        let asked = await library.asked
        XCTAssertEqual(asked, [0, 200])
    }

    func testAChangedLibraryReplacesEveryPage() async throws {
        let rows = try await listing()
        await library.change(total: 120)
        var resets = 0
        rows.arrived = { if $0 == nil { resets += 1 } }
        XCTAssertNil(rows[150]) // asked for under the old revision, which the library refuses
        try await eventually("the new revision") { rows.revision == 2 }
        XCTAssertEqual(rows.total, 120)
        XCTAssertEqual(resets, 1)
        try await eventually("a page of the new revision") { rows[110] == 110 }
    }

    func testAFailedPageIsAskedForAgainAFewTimes() async throws {
        let rows = try await listing()
        rows.arrived = { range in if let range { _ = rows[range.lowerBound] } }
        await library.fail(times: 2)
        XCTAssertNil(rows[100])
        try await eventually("the page after two failures") { rows[100] == 100 }

        await library.fail(times: .max)
        XCTAssertNil(rows[200])
        try await Task.sleep(for: .milliseconds(300))
        let asked = await library.asked
        XCTAssertEqual(asked.filter { $0 == 200 }.count, 4)
    }

    func testAPageGivenUpOnIsAskedForOnceTheLibraryAnswersAgain() async throws {
        let rows = try await listing()
        rows.arrived = { range in if range?.contains(200) == true { _ = rows[200] } }
        await library.fail(times: 4)
        XCTAssertNil(rows[200])
        try await Task.sleep(for: .milliseconds(300))
        XCTAssertNil(rows[200])
        rows.refresh()
        try await eventually("the page given up on") { rows[200] == 200 }
    }

    func testOnlyThePagesReadLastAreKept() async throws {
        let rows = try await listing(maxPages: 2)
        _ = rows[100]
        try await eventually("the second page") { rows[100] == 100 }
        _ = rows[0]
        _ = rows[200]
        try await eventually("the third page") { rows[200] == 200 }
        XCTAssertEqual(rows[0], 0)
        XCTAssertNil(rows[100])
    }
}
