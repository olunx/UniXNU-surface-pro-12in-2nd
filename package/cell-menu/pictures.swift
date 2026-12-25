// SPDX-License-Identifier: BSD-2-Clause-Patent
// The pictures of the programs (round 89). The list of programs shows none on this machine, while a search shows the one it finds. This asks the
// system for the picture of each program, one after the other, in the sizes the lists use, a while after login: once so that every picture is
// drawn and kept by the system's own service before the list is opened, and once more a little later to count how many came. The counts, never a
// file or a picture, go to /private/tmp/surface-pictures.txt, from where tools/build-wifi-log.py takes them into the boot log.
import AppKit

extension Controller {
    static let notes = "/private/tmp/surface-pictures.txt"

    func programs() -> [String] {
        let places = ["/Applications", "/System/Applications", "/System/Applications/Utilities", "/System/Library/CoreServices/Applications",
                      NSHomeDirectory() + "/Applications"]
        var found: [String] = []
        for place in places {
            let names = (try? FileManager.default.contentsOfDirectory(atPath: place)) ?? []
            found += names.filter { $0.hasSuffix(".app") }.sorted().map { place + "/" + $0 }
        }
        return found
    }

    // What the picture looks like, as a number: 0 when nothing is drawn. The same number for two programs is the same picture.
    func look(at path: String, side: Int) -> UInt64 {
        guard let bitmap = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: side * 2, pixelsHigh: side * 2, bitsPerSample: 8, samplesPerPixel: 4,
                                            hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: side * 8, bitsPerPixel: 32),
              let context = NSGraphicsContext(bitmapImageRep: bitmap) else { return 0 }
        bitmap.size = NSSize(width: side, height: side)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = context
        NSWorkspace.shared.icon(forFile: path).draw(in: NSRect(x: 0, y: 0, width: side, height: side))
        context.flushGraphics()
        NSGraphicsContext.restoreGraphicsState()
        guard let bytes = bitmap.bitmapData else { return 0 }
        var sum: UInt64 = 14_695_981_039_346_656_037
        var drawn = false
        for index in 0..<(side * 8 * side * 2) {
            if bytes[index] != 0 { drawn = true }
            sum = (sum ^ UInt64(bytes[index])) &* 1_099_511_628_211
        }
        return drawn ? sum : 0
    }

    func preparePictures() {
        try? FileManager.default.removeItem(atPath: Controller.notes)
        DispatchQueue.main.asyncAfter(deadline: .now() + 40) { [weak self] in self?.pass(1, []) }
    }

    func pass(_ number: Int, _ lines: [String]) {
        let list = programs()
        var seen: [UInt64] = []
        func next(_ index: Int) {
            if index < list.count {
                for side in [16, 32, 128] { _ = look(at: list[index], side: side) }
                seen.append(look(at: list[index], side: 64))
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.1) { next(index + 1) }
                return
            }
            var often: [UInt64: Int] = [:]
            for one in seen where one != 0 { often[one, default: 0] += 1 }
            let shared = often.values.filter { $0 > 2 }.reduce(0, +)
            let empty = seen.filter { $0 == 0 }.count
            let words = lines + ["look \(number): \(list.count) programs, \(seen.count - shared - empty) with a picture of their own, \(shared) with one that several have, \(empty) with none"]
            let all = number == 3 ? words + ["done"] : words
            try? (all.joined(separator: "\n") + "\n").write(toFile: Controller.notes, atomically: true, encoding: .utf8)
            if number < 3 { DispatchQueue.main.asyncAfter(deadline: .now() + 15) { [weak self] in self?.pass(number + 1, words) } }
        }
        next(0)
    }
}
