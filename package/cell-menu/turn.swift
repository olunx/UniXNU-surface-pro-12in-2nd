// SPDX-License-Identifier: MIT
// The picture turns with the tablet (2026-12-29, switch sens): stood on its side, macOS is given the upright size that was until now chosen by
// hand, with its top where the tablet's upper edge is; stood back, it gets the size it had. The motion sensor alone decides, with the keyboard
// on or off (the owner's wish). The kernel says which side is up (kern.surface_side: 1 as a laptop, 2 left edge up, 3 right edge up, 4 upside
// down, 0 not known or locked, -1 without the sensors; it takes 0.4 s of standing still) and turns the picture of an upright size
// (kern.surface_turn).
//
// Locked with "Lock Rotation" in the menu bar app (kern.surface_turn_lock, kept as turnlock in org.surface.cell and given to the kernel again
// here after a login): the picture stays as it is; unlocked, it turns to the side that is up then.
//
// Only a change of side does anything: a size chosen by hand afterwards stays until the tablet is turned again, and an upright size chosen by hand
// is never put back. Left and right the other way round: defaults write org.surface.cell autoturn -int 2 (1 as it comes, 0 never), then log in
// again; at once and for this start only: sysctl kern.surface_autoturn=2.
// Compiled together with main.swift when it compiles (tools/build-cell-menu.py tries with it, then without).
import AppKit
import CoreGraphics
import Darwin

final class Turner: NSObject {
    static let shared = Turner()
    private var timer: Timer?
    private var side: Int32 = 1                                     // what was last acted on; every start begins as a laptop
    private var before: CGDisplayMode?                              // the size in use before the tablet was turned
    private var failures = 0
    private var quiet = 0                                           // looks without sensors

    func start() {
        // At once, before the sensors are up; a kernel without them has no such value and refuses it.
        if let lock = UserDefaults(suiteName: "org.surface.cell")?.object(forKey: "turnlock") as? Int, lock == 1 { write("kern.surface_turn_lock", 1) }
        let every = Timer(timeInterval: 0.5, target: self, selector: #selector(look), userInfo: nil, repeats: true)
        every.tolerance = 0.2
        RunLoop.main.add(every, forMode: .common)
        timer = every
    }

    private func write(_ name: String, _ value: Int32) {
        var wanted = value
        _ = sysctlbyname(name, nil, nil, &wanted, MemoryLayout<Int32>.size)
    }

    private func panel() -> CGDirectDisplayID? {
        var ids = [CGDirectDisplayID](repeating: 0, count: 8)
        var count: UInt32 = 0
        guard CGGetActiveDisplayList(8, &ids, &count) == .success, count > 0 else { return nil }
        let shown = ids.prefix(Int(count))
        return shown.first(where: { CGDisplayIsBuiltin($0) != 0 }) ?? (count == 1 ? shown.first : nil)
    }

    private func upright(_ display: CGDirectDisplayID) -> CGDisplayMode? {
        let options = [kCGDisplayShowDuplicateLowResolutionModes as String: true] as CFDictionary
        guard let all = CGDisplayCopyAllDisplayModes(display, options) as? [CGDisplayMode] else { return nil }
        return all.filter { $0.isUsableForDesktopGUI() && $0.height > $0.width && $0.pixelWidth == 2 * $0.width }.max(by: { $0.width < $1.width })
    }

    private func show(_ mode: CGDisplayMode, on display: CGDirectDisplayID) -> Bool {
        var config: CGDisplayConfigRef?
        guard CGBeginDisplayConfiguration(&config) == .success else { return false }
        guard CGConfigureDisplayWithDisplayMode(config, display, mode, nil) == .success else {
            CGCancelDisplayConfiguration(config)
            return false
        }
        guard CGCompleteDisplayConfiguration(config, .forSession) == .success else { return false }
        write("kern.surface_display_draws", Int32(mode.pixelWidth))
        return true
    }

    @objc private func look() {
        guard let now = readInt("kern.surface_side"), now >= 0 else {
            quiet += 1
            if quiet > 1200 { timer?.invalidate(); timer = nil }    // ten minutes: a start without the sensors
            return
        }
        if quiet >= 0 {                                             // the sensors have come up: the user's own setting, once
            quiet = -1
            if let own = UserDefaults(suiteName: "org.surface.cell")?.object(forKey: "autoturn") as? Int, own >= 0, own <= 2 { write("kern.surface_autoturn", Int32(own)) }
        }
        let wanted: Int32 = now == 4 ? 1 : now                      // upside down is a laptop's picture too: the panel's own way up
        guard wanted != 0, wanted != side, let display = panel(), CGDisplayIsAsleep(display) == 0, let current = CGDisplayCopyDisplayMode(display) else { return }
        var done = true
        if wanted == 1 {
            if let old = before {
                done = current.height <= current.width || show(old, on: display)      // chosen otherwise by hand meanwhile: left alone
                if done { before = nil }
            }
        } else {
            write("kern.surface_turn", wanted == 2 ? 0 : 1)         // 0: the picture's top at the panel's left edge
            if current.height <= current.width, let mode = upright(display) {
                done = show(mode, on: display)
                if done { before = current }
            }
        }
        failures = done ? 0 : failures + 1
        if done || failures >= 5 { side = wanted; failures = 0 }
    }
}
