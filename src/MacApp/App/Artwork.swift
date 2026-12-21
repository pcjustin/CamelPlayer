// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

import AppKit
import CamelServer

/// The covers and pictures shown, read through the Server and kept while there is room.
@MainActor
final class Artwork {
    enum Source: Hashable {
        case album(Int64)
        case folder(Int64)
        case artist(String)
        /// The file's own picture, or its album's cover.
        case track(String)
        /// The same, large.
        case cover(String)
    }

    private final class Kept {
        let path: String
        let image: CGImage
        init(_ path: String, _ image: CGImage) { (self.path, self.image) = (path, image) }
    }

    private let kept = NSCache<NSString, Kept>()
    var link: ServerLink?

    init() { kept.totalCostLimit = 96 << 20 }

    /// What was shown for it last, at once.
    func last(_ source: Source) -> CGImage? { kept.object(forKey: key(source))?.image }

    func image(_ source: Source) async -> CGImage? {
        guard let link else { return nil }
        var request = Server.ArtworkRequest()
        switch source {
        case .album(let id): (request.kind, request.id) = (.Album, id)
        case .folder(let id): (request.kind, request.id) = (.Folder, id)
        case .artist(let name): (request.kind, request.name) = (.Artist, std.string(name))
        case .track(let path): (request.kind, request.path) = (.Track, std.string(path))
        case .cover(let path): (request.kind, request.path, request.pixels) = (.Track, std.string(path), 1024)
        }
        let asked = request
        let found: String?
        do { found = try await link.read { $0.artwork(asked, $1) } } catch { return last(source) }
        guard let path = found else {
            kept.removeObject(forKey: key(source))
            return nil
        }
        if let same = kept.object(forKey: key(source)), same.path == path { return same.image }
        guard let image = await Self.decode(path) else { return nil }
        kept.setObject(Kept(path, image), forKey: key(source), cost: image.bytesPerRow * image.height)
        return image
    }

    func forget(_ source: Source) { kept.removeObject(forKey: key(source)) }

    private func key(_ source: Source) -> NSString {
        switch source {
        case .album(let id): "album:\(id)" as NSString
        case .folder(let id): "folder:\(id)" as NSString
        case .artist(let name): "artist:\(name)" as NSString
        case .track(let path): "track:\(path)" as NSString
        case .cover(let path): "cover:\(path)" as NSString
        }
    }

    @concurrent
    private nonisolated static func decode(_ path: String) async -> CGImage? {
        guard let source = CGImageSourceCreateWithURL(URL(filePath: path) as CFURL, nil),
              let image = CGImageSourceCreateImageAtIndex(source, 0, nil) else { return nil }
        // In the screen's own format, so drawing it on the main thread converts nothing.
        guard let space = CGColorSpace(name: CGColorSpace.sRGB),
              let bitmap = CGContext(data: nil, width: image.width, height: image.height, bitsPerComponent: 8, bytesPerRow: 0, space: space,
                                     bitmapInfo: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        else { return image }
        bitmap.draw(image, in: CGRect(x: 0, y: 0, width: image.width, height: image.height))
        return bitmap.makeImage() ?? image
    }
}
