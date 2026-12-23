// SPDX-License-Identifier: MIT
// "显示大小" in the menu bar tool: the sharp sizes of the built-in panel, all in one place (the owner, 2026-12-23). The display driver
// offers macOS several sizes to draw at (scripts/build-yoga-display.py, round 60); here they are listed and switched with the system's
// own display calls, so macOS itself remembers the choice. Sharp means two pixels a point, or the panel's own size at one pixel a point
// (Windows's 100 percent: everything at its smallest), so only those modes are shown. A new size is
// tried first and kept only when confirmed within fifteen seconds: a size that shows nothing undoes itself.
// Round 82: after every change the display driver is told how many pixels across macOS now draws at (kern.surface_display_draws).
// After a sleep macOS can change its drawing without telling the driver, and the panel then showed a part of the picture.
// Compiled together with main.swift when it compiles (tools/build-cell-menu.py tries with it, then without).
import AppKit
import CoreGraphics
import Darwin

struct ScreenSize {
    let mode: CGDisplayMode
    let width: Int
    let height: Int
}

var gScreenSizes: [ScreenSize] = []

func screenSizes() -> [ScreenSize] {
    let options = [kCGDisplayShowDuplicateLowResolutionModes as String: true] as CFDictionary
    guard let all = CGDisplayCopyAllDisplayModes(CGMainDisplayID(), options) as? [CGDisplayMode] else { return [] }
    var found: [Int: ScreenSize] = [:]
    for mode in all where mode.isUsableForDesktopGUI() {
        // Sharp: two pixels a point, or the panel's own 2196 pixels at one pixel a point (Windows's 100 percent; round 72).
        let sharp = mode.pixelWidth == 2 * mode.width || (mode.width == 2196 && mode.pixelWidth == 2196)
        if sharp && found[mode.width] == nil { found[mode.width] = ScreenSize(mode: mode, width: mode.width, height: mode.height) }
    }
    return found.values.sorted { $0.width < $1.width }
}

func setScreen(_ mode: CGDisplayMode, keep: Bool) -> Bool {
    var config: CGDisplayConfigRef?
    guard CGBeginDisplayConfiguration(&config) == .success else { return false }
    guard CGConfigureDisplayWithDisplayMode(config, CGMainDisplayID(), mode, nil) == .success else {
        CGCancelDisplayConfiguration(config)
        return false
    }
    guard CGCompleteDisplayConfiguration(config, keep ? .permanently : .forSession) == .success else { return false }
    var across = Int32(mode.pixelWidth)
    _ = sysctlbyname("kern.surface_display_draws", nil, nil, &across, MemoryLayout<Int32>.size)
    return true
}

extension Controller {
    func addSizes() {
        gScreenSizes = screenSizes()
        let current = CGDisplayCopyDisplayMode(CGMainDisplayID())
        let list = NSMenu()
        for (index, size) in gScreenSizes.enumerated() {
            // The panel is 2196 pixels across; Windows scales it in steps of 25 percent and recommends 150.
            let percent = 219600.0 / Double(size.width)
            let step = (percent / 25.0).rounded() * 25.0
            var title = "\(size.width) × \(size.height)"
            if abs(percent - step) < 1.0 { title += step == 150.0 ? "（同 Windows 150%，推荐）" : "（同 Windows \(Int(step))%）" }
            let entry = NSMenuItem(title: title, action: #selector(chooseSize(_:)), keyEquivalent: "")
            entry.target = self
            entry.tag = index
            if let current = current, current.width == size.width, current.pixelWidth == size.mode.pixelWidth { entry.state = .on }
            list.addItem(entry)
        }
        if gScreenSizes.count < 2 { list.addItem(line("这次启动只有一种清晰大小")) }
        let sizeItem = NSMenuItem(title: "显示大小", action: nil, keyEquivalent: "")
        sizeItem.submenu = list
        menu.addItem(NSMenuItem.separator())
        menu.addItem(sizeItem)
    }

    @objc func chooseSize(_ sender: NSMenuItem) {
        guard sender.tag >= 0, sender.tag < gScreenSizes.count else { return }
        let wanted = gScreenSizes[sender.tag].mode
        let before = CGDisplayCopyDisplayMode(CGMainDisplayID())
        guard setScreen(wanted, keep: false) else {
            let failed = NSAlert()
            failed.messageText = "没有切换成功"
            NSApp.activate(ignoringOtherApps: true)
            failed.runModal()
            return
        }
        let alert = NSAlert()
        alert.messageText = "保留这个显示大小吗？"
        alert.informativeText = "15 秒内不选择会自动恢复原来的大小。"
        alert.addButton(withTitle: "保留")
        alert.addButton(withTitle: "恢复")
        let limit = Timer(timeInterval: 15, repeats: false) { _ in NSApp.abortModal() }
        RunLoop.main.add(limit, forMode: .modalPanel)
        NSApp.activate(ignoringOtherApps: true)
        let answer = alert.runModal()
        limit.invalidate()
        if answer == .alertFirstButtonReturn {
            _ = setScreen(wanted, keep: true)
        } else if let before = before {
            _ = setScreen(before, keep: false)
        }
    }
}
