// SPDX-License-Identifier: MIT
// The 5G connection in the menu bar: where the modem is registered, the two switches (mobile data, data when roaming) and how much has
// been used today and this month. It reads the kernel driver's sysctl values (package/yoga-usb/surface_cell_ctl.c). A switch is changed
// at once, without a password since round 81 (the owner's decision), and written down in this user's own preferences (org.surface.cell)
// for the next start, where /private/var/ngpu/etc/cell/apply.sh sets it again at login. Usage is kept in ~/Library/Application Support/Surface5G/usage.json:
// bytes per day, nothing else. No number of the device or the SIM and no address is read, shown or stored. Since round 80 the networks
// around can be looked for and one chosen by hand (operators.swift, when that file compiles): their names are shown in the menu only.
// Since round 60 the menu also holds the screen's sharp sizes (sizes.swift), when that file compiles.
// Since round 89 it asks for every program's picture once after login (pictures.swift, when that file compiles).
// Since 2026-12-29 it turns the picture with the tablet (turn.swift, when that file compiles).
// Since round 91 it opens the login page of a Wi-Fi network when the system does not (portal.swift, when that file compiles).
// Built by tools/build-cell-menu.py with -swift-version 5; started for the logged-in user by a launchd agent.
import AppKit
import Darwin

func readInt(_ name: String) -> Int32? {
    var value: Int32 = 0
    var size = MemoryLayout<Int32>.size
    return sysctlbyname(name, &value, &size, nil, 0) == 0 ? value : nil
}

func readQuad(_ name: String) -> UInt64? {
    var value: UInt64 = 0
    var size = MemoryLayout<UInt64>.size
    return sysctlbyname(name, &value, &size, nil, 0) == 0 ? value : nil
}

func bootSecond() -> Int {
    var time = timeval()
    var size = MemoryLayout<timeval>.size
    return sysctlbyname("kern.boottime", &time, &size, nil, 0) == 0 ? Int(time.tv_sec) : 0
}

func amount(_ bytes: UInt64) -> String {
    let megabytes = Double(bytes) / 1_048_576.0
    if megabytes >= 1024.0 { return String(format: "%.2f GB", megabytes / 1024.0) }
    return String(format: "%.0f MB", megabytes)
}

struct Usage: Codable {
    var boot = 0                        // the start these counters belong to
    var received: UInt64 = 0            // the kernel's counters when last looked at
    var sent: UInt64 = 0
    var days: [String: [UInt64]] = [:]  // "2026-12-22": [received, sent]
    var resetDay = 1                    // the day of the month a new period begins
}

final class Store {
    let file: URL
    var usage = Usage()

    init() {
        let home = FileManager.default.homeDirectoryForCurrentUser
        let folder = home.appendingPathComponent("Library/Application Support/Surface5G", isDirectory: true)
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        file = folder.appendingPathComponent("usage.json")
        if let data = try? Data(contentsOf: file), let saved = try? JSONDecoder().decode(Usage.self, from: data) { usage = saved }
    }

    static func key(_ date: Date) -> String {
        let parts = Calendar.current.dateComponents([.year, .month, .day], from: date)
        return String(format: "%04d-%02d-%02d", parts.year ?? 0, parts.month ?? 0, parts.day ?? 0)
    }

    // What the counters have grown by since the last look goes to today. After a restart they begin at zero again.
    func take(received: UInt64, sent: UInt64) {
        let boot = bootSecond()
        let sameStart = boot == usage.boot && received >= usage.received && sent >= usage.sent
        let moreReceived = sameStart ? received - usage.received : received
        let moreSent = sameStart ? sent - usage.sent : sent
        usage.boot = boot
        usage.received = received
        usage.sent = sent
        if moreReceived == 0 && moreSent == 0 { return }
        let today = Store.key(Date())
        var day = usage.days[today] ?? [0, 0]
        if day.count < 2 { day = [0, 0] }
        day[0] += moreReceived
        day[1] += moreSent
        usage.days[today] = day
        if usage.days.count > 400 {                                   // about a year is kept
            for old in usage.days.keys.sorted().prefix(usage.days.count - 400) { usage.days.removeValue(forKey: old) }
        }
        save()
    }

    func save() {
        if let data = try? JSONEncoder().encode(usage) { try? data.write(to: file, options: .atomic) }
    }

    func today() -> UInt64 {
        let day = usage.days[Store.key(Date())] ?? [0, 0]
        return day.reduce(0, +)
    }

    // From the last reset day up to now.
    func period() -> UInt64 {
        let calendar = Calendar.current
        let now = Date()
        var parts = calendar.dateComponents([.year, .month, .day], from: now)
        let reset = min(max(usage.resetDay, 1), 28)
        if (parts.day ?? 1) < reset {
            if let earlier = calendar.date(byAdding: .month, value: -1, to: now) { parts = calendar.dateComponents([.year, .month], from: earlier) }
        }
        parts.day = reset
        guard let start = calendar.date(from: parts) else { return 0 }
        let first = Store.key(start)
        var total: UInt64 = 0
        for (day, bytes) in usage.days where day >= first { total += bytes.reduce(0, +) }
        return total
    }
}

final class Controller: NSObject, NSApplicationDelegate, NSMenuDelegate {
    let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    let menu = NSMenu()
    let store = Store()
    var timer: Timer?

    func applicationDidFinishLaunching(_ notification: Notification) {
#if HELPER
        // Built beside ErhaiStatus (tools/build-cell-menu.py), which has the 5G switches, the usage, the networks, the restart to
        // Windows and the logs since 2026-12-27: no menu here and no counting, only what works in the background.
        item.isVisible = false
        watchScreen()
#else
        menu.delegate = self
        menu.autoenablesItems = false
        item.menu = menu
        look()
        let every = Timer(timeInterval: 15, repeats: true) { [weak self] _ in self?.look() }
        RunLoop.main.add(every, forMode: .common)
        timer = every
#endif
#if PICTURES
        preparePictures()                                          // pictures.swift: every program's picture asked for once after login
#endif
#if PORTAL
        Portal.shared.start()                                      // portal.swift: a Wi-Fi network's login page
#endif
#if TURN
        Turner.shared.start()                                      // turn.swift: the picture turns with the tablet
#endif
    }

#if HELPER
    var screenWatch: NSObjectProtocol?

    // Without the menu's "显示大小" a size is chosen in System Settings. The display driver is told how many pixels across macOS
    // then draws at, as sizes.swift did after its own changes (kern.surface_display_draws, round 82): the driver takes it if it is
    // one of its sizes. Of the built-in panel when macOS marks one, else of the only display; nothing with several and none marked.
    func watchScreen() {
        screenWatch = NotificationCenter.default.addObserver(forName: NSApplication.didChangeScreenParametersNotification, object: nil, queue: .main) { _ in
            var ids = [CGDirectDisplayID](repeating: 0, count: 8)
            var count: UInt32 = 0
            guard CGGetActiveDisplayList(8, &ids, &count) == .success, count > 0 else { return }
            let shown = ids.prefix(Int(count))
            guard let panel = shown.first(where: { CGDisplayIsBuiltin($0) != 0 }) ?? (count == 1 ? shown.first : nil),
                  let mode = CGDisplayCopyDisplayMode(panel) else { return }
            var across = Int32(mode.pixelWidth)
            _ = sysctlbyname("kern.surface_display_draws", nil, nil, &across, MemoryLayout<Int32>.size)
        }
    }
#endif

    func menuNeedsUpdate(_ menu: NSMenu) { look(); build() }

    func look() {
        if let received = readQuad("kern.surface_cell_rx_bytes"), let sent = readQuad("kern.surface_cell_tx_bytes") {
            store.take(received: received, sent: sent)
        }
        guard let button = item.button else { return }
        guard let state = readInt("kern.surface_cell_state"), let data = readInt("kern.surface_cell_data") else {
            button.attributedTitle = NSAttributedString(string: "5G –", attributes: [.foregroundColor: NSColor.secondaryLabelColor])
            return
        }
        let registered = state & 15, connected = state & 16 != 0
        var text = "5G"
        var colour = NSColor.labelColor
        if data == 0 { text = "5G 关"; colour = NSColor.secondaryLabelColor }
        else if registered == 2 { text = connected ? "5G 漫游" : "5G 漫游·未连"; colour = NSColor.systemOrange }
        else if !connected { text = "5G …"; colour = NSColor.secondaryLabelColor }
        button.attributedTitle = NSAttributedString(string: text, attributes: [.foregroundColor: colour])
    }

    func line(_ text: String) -> NSMenuItem {
        let entry = NSMenuItem(title: text, action: nil, keyEquivalent: "")
        entry.isEnabled = false
        return entry
    }

    func build() {
        menu.removeAllItems()
        let state = readInt("kern.surface_cell_state"), data = readInt("kern.surface_cell_data"), roaming = readInt("kern.surface_cell_roaming")
        if let state = state, let data = data, let roaming = roaming {
            let registered = state & 15, connected = state & 16 != 0, signal = Int(state >> 8 & 255)
            let place = registered == 1 ? "本地网络" : registered == 2 ? "漫游中" : "未注册"
            let bars = signal > 31 ? "信号未知" : "信号 \((signal * 5 + 15) / 31)/5"
            menu.addItem(line("\(place) · \(connected ? "已连接" : "未连接") · \(bars)"))
            menu.addItem(NSMenuItem.separator())
            let dataItem = NSMenuItem(title: "移动数据", action: #selector(switchData(_:)), keyEquivalent: "")
            dataItem.target = self
            dataItem.state = data != 0 ? .on : .off
            menu.addItem(dataItem)
            let roamItem = NSMenuItem(title: "漫游时也使用数据", action: #selector(switchRoaming(_:)), keyEquivalent: "")
            roamItem.target = self
            roamItem.state = roaming != 0 ? .on : .off
            menu.addItem(roamItem)
#if OPERATORS
            addOperators()                                          // operators.swift: looking for networks, choosing one by hand
#endif
        } else {
            menu.addItem(line("这次启动没有开启 5G"))
        }
        menu.addItem(NSMenuItem.separator())
        menu.addItem(line("今天：\(amount(store.today()))"))
        menu.addItem(line("本期：\(amount(store.period()))（每月 \(store.usage.resetDay) 号起算）"))
        let days = NSMenu()
        for day in 1...28 {
            let entry = NSMenuItem(title: "\(day) 号", action: #selector(chooseDay(_:)), keyEquivalent: "")
            entry.target = self
            entry.tag = day
            entry.state = day == store.usage.resetDay ? .on : .off
            days.addItem(entry)
        }
        let dayItem = NSMenuItem(title: "每月起算日", action: nil, keyEquivalent: "")
        dayItem.submenu = days
        menu.addItem(dayItem)
#if DISPLAY_SIZES
        addSizes()                                                  // sizes.swift: the sharp sizes of the screen
#endif
#if WINDOWS
        addWindows()                                                // windows.swift: the next start goes to Windows, once
        addLogs()                                                   // windows.swift: from the internal disk only
#endif
        menu.addItem(NSMenuItem.separator())
        let quit = NSMenuItem(title: "退出", action: #selector(quit(_:)), keyEquivalent: "")
        quit.target = self
        menu.addItem(quit)
    }

    // The kernel's value now, and the note for the next start in this user's own preferences. Until round 81 both were root's and the
    // system asked for the administrator's password.
    func change(_ name: String, to value: Int) {
        var wanted = Int32(value)
        if sysctlbyname("kern.surface_cell_\(name)", nil, nil, &wanted, MemoryLayout<Int32>.size) == 0 {
            UserDefaults(suiteName: "org.surface.cell")?.set(value, forKey: name)
        } else {
            let alert = NSAlert()
            alert.messageText = "没有切换成功"
            alert.informativeText = "这次启动没有开启 5G，或者 5G 还没准备好。"
            NSApp.activate(ignoringOtherApps: true)
            alert.runModal()
        }
        look()
    }

    @objc func switchData(_ sender: NSMenuItem) {
        let on = sender.state != .on
        change("data", to: on ? 1 : 0)
    }

    @objc func switchRoaming(_ sender: NSMenuItem) {
        let on = sender.state != .on
        change("roaming", to: on ? 1 : 0)
    }

    @objc func chooseDay(_ sender: NSMenuItem) {
        store.usage.resetDay = sender.tag
        store.save()
    }

    @objc func quit(_ sender: NSMenuItem) { NSApp.terminate(nil) }
}

let application = NSApplication.shared
let controller = Controller()
application.delegate = controller
application.setActivationPolicy(.accessory)
application.run()
