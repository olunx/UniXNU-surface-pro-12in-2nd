// SPDX-License-Identifier: BSD-2-Clause-Patent
// "重启到 Windows" in the menu bar tool: this once, then macOS again. The kernel leaves a note on the system disk (kern.surface_windows,
// package/yoga-usb/surface_optim_ctl.c), the machine restarts, and this port's loader finds the note and asks the firmware for Windows
// once (patches/loader/Once.c). No password: it changes nothing but where the next start goes. Without that kernel value the item is not shown.
// The restart is the system's own (the event the Apple menu sends), so programs with unsaved work ask as always and can stop it; the
// note then stays, and the menu offers to take it back.
import AppKit
import Darwin

extension Controller {
    func addWindows() {
        guard let noted = readInt("kern.surface_windows") else { return }
        menu.addItem(NSMenuItem.separator())
        let entry: NSMenuItem
        if noted == 1 {
            menu.addItem(line("下次启动会进 Windows（仅一次）"))
            entry = NSMenuItem(title: "取消，下次仍进 macOS", action: #selector(keepMacOS(_:)), keyEquivalent: "")
        } else {
            entry = NSMenuItem(title: "重启到 Windows…", action: #selector(restartToWindows(_:)), keyEquivalent: "")
        }
        entry.target = self
        menu.addItem(entry)
    }

    func note(_ value: Int32) -> Bool {
        var wanted = value
        return sysctlbyname("kern.surface_windows", nil, nil, &wanted, MemoryLayout<Int32>.size) == 0
    }

    func tell(_ title: String, _ text: String) {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = text
        NSApp.activate(ignoringOtherApps: true)
        alert.runModal()
    }

    @objc func keepMacOS(_ sender: NSMenuItem) {
        if !note(0) { tell("没有取消成功", "系统盘没有写进去。下次启动可能会进 Windows，再重启一次就回到 macOS。") }
    }

    @objc func restartToWindows(_ sender: NSMenuItem) {
        let alert = NSAlert()
        alert.messageText = "现在重启到 Windows？"
        alert.informativeText = "只这一次。从 Windows 再重启，就回到 macOS。请先保存好正在做的事。"
        alert.addButton(withTitle: "重启到 Windows")
        alert.addButton(withTitle: "取消")
        NSApp.activate(ignoringOtherApps: true)
        guard alert.runModal() == .alertFirstButtonReturn else { return }
        guard note(1) else {
            tell("没有重启", "系统盘没有写进去，什么都没有改变。")
            return
        }
        // 'aevt' 'rrst' to loginwindow: kAERestart.
        let target = NSAppleEventDescriptor(bundleIdentifier: "com.apple.loginwindow")
        let event = NSAppleEventDescriptor.appleEvent(withEventClass: AEEventClass(0x6165_7674), eventID: AEEventID(0x7272_7374), targetDescriptor: target,
                                                      returnID: AEReturnID(-1), transactionID: AETransactionID(0))
        do {
            _ = try event.sendEvent(options: [.noReply], timeout: 10)
        } catch {
            tell("请自己点重新启动", "已经记下：下次启动进 Windows。系统没有接受自动重启，请从苹果菜单选“重新启动”。")
        }
    }
}
