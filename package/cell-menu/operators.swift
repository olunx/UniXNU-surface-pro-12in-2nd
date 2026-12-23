// SPDX-License-Identifier: MIT
// "运营商" in the menu bar tool (the owner, 2026-12-23: when the automatic choice of network does not connect, look for the networks
// around and choose one by hand). The kernel driver does the work (package/yoga-usb/surface_mbim.c, surface_cell_ctl.c):
//   kern.surface_cell_scan        1 starts a look around (any user); read: 0 never, 1 asked, 2 looking, 3 done, 4 failed, -1 no 5G here
//   kern.surface_cell_operators   the list of the last look, a network a line: number, state, signal, name, tabs between
//   kern.surface_cell_operator    "auto 52501 0 0": mode, the network's number, the last choice's state (2 sent, 3 taken, 4 refused)
// A choice is made with the administrator's password, like the two switches, and a choice by hand is written down for the next start
// (/Library/Preferences/org.surface.cell, operator: the network's number); choosing "自动选择" removes that note.
// The names of the networks are shown in this menu while it is open and nowhere else: not stored, not logged. Only a network's number,
// checked to be 5 or 6 digits, is ever put into the command that runs as root.
// Compiled together with main.swift when it compiles (tools/build-cell-menu.py tries with it, then without).
import AppKit
import Darwin

struct NetworkFound {
    let id: String
    let state: Int
    let signal: Int
    let name: String
}

var gNetworksFound: [NetworkFound] = []

func readText(_ name: String) -> String? {
    var size = 2048
    var buffer = [CChar](repeating: 0, count: 2049)
    if sysctlbyname(name, &buffer, &size, nil, 0) != 0 { return nil }
    return String(cString: buffer)
}

func isNetworkNumber(_ text: String) -> Bool {
    let digits = "0123456789"
    return (text.count == 5 || text.count == 6) && text.allSatisfy { digits.contains($0) }
}

func networksFound() -> [NetworkFound] {
    guard let text = readText("kern.surface_cell_operators") else { return [] }
    var found: [NetworkFound] = []
    for row in text.split(separator: "\n") {
        let parts = row.split(separator: "\t", maxSplits: 3, omittingEmptySubsequences: false)
        if parts.count < 3 { continue }
        let id = String(parts[0])
        if !isNetworkNumber(id) { continue }
        let name = parts.count > 3 ? String(parts[3]).trimmingCharacters(in: .whitespaces) : ""
        found.append(NetworkFound(id: id, state: Int(String(parts[1])) ?? 0, signal: Int(String(parts[2])) ?? 99, name: name))
    }
    return found
}

// Mode ("auto", "manual", "unknown"), the network's number ("-" when not known), the last choice's state.
func networkNow() -> (String, String, Int) {
    let words = (readText("kern.surface_cell_operator") ?? "").split(separator: " ").map { String($0) }
    let mode = words.count > 0 ? words[0] : "unknown"
    let number = words.count > 1 ? words[1] : "-"
    let choice = words.count > 2 ? (Int(words[2]) ?? 0) : 0
    return (mode, number, choice)
}

extension Controller {
    func addOperators() {
        guard let scan = readInt("kern.surface_cell_scan"), scan >= 0 else { return }        // no data connection in this start
        let (mode, number, choice) = networkNow()
        let list = NSMenu()
        list.autoenablesItems = false
        var head = mode == "manual" ? "当前：手动选择" : mode == "auto" ? "当前：自动选择" : "当前：未知"
        if number != "-" { head += "（\(number)）" }
        list.addItem(line(head))
        if choice == 1 || choice == 2 { list.addItem(line("正在切换，请稍等…")) }
        if choice == 4 { list.addItem(line("上一次切换没有成功")) }
        list.addItem(NSMenuItem.separator())
        let automatic = NSMenuItem(title: "自动选择", action: #selector(chooseAutomatic(_:)), keyEquivalent: "")
        automatic.target = self
        automatic.state = mode == "auto" ? .on : .off
        list.addItem(automatic)
        let looking = scan == 1 || scan == 2
        let search = NSMenuItem(title: looking ? "正在搜索…（要一到三分钟）" : "搜索运营商（要一到三分钟，期间可能断网）",
                                action: #selector(searchNetworks(_:)), keyEquivalent: "")
        search.target = self
        search.isEnabled = !looking
        list.addItem(search)
        if scan == 4 { list.addItem(line("上一次搜索没有成功，可以再试一次")) }
        if scan == 3 {
            gNetworksFound = networksFound()
            list.addItem(NSMenuItem.separator())
            if gNetworksFound.isEmpty { list.addItem(line("没有搜到运营商")) }
            for (index, network) in gNetworksFound.enumerated() {
                var title = network.name.isEmpty ? network.id : "\(network.name)（\(network.id)）"
                if network.signal >= 0 && network.signal <= 31 { title += " · 信号 \((network.signal * 5 + 15) / 31)/5" }
                if network.state & 1 != 0 { title += " · 本网" }
                if network.state & 2 != 0 { title += " · 不允许" }
                let entry = NSMenuItem(title: title, action: #selector(chooseNetwork(_:)), keyEquivalent: "")
                entry.target = self
                entry.tag = index
                entry.state = (mode == "manual" && network.id == number) ? .on : .off
                list.addItem(entry)
            }
        }
        let operatorItem = NSMenuItem(title: "运营商", action: nil, keyEquivalent: "")
        operatorItem.submenu = list
        menu.addItem(operatorItem)
    }

    func tell(_ title: String, _ text: String) {
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = text
        NSApp.activate(ignoringOtherApps: true)
        alert.runModal()
    }

    @objc func searchNetworks(_ sender: NSMenuItem) {
        var one: Int32 = 1
        if sysctlbyname("kern.surface_cell_scan", nil, nil, &one, MemoryLayout<Int32>.size) != 0 {
            tell("没有开始搜索", "这次启动没有开启 5G，或者 5G 还没准备好。")
            return
        }
        let watch = Timer(timeInterval: 5, repeats: true) { [weak self] timer in
            let state = readInt("kern.surface_cell_scan") ?? -1
            if state == 1 || state == 2 { return }
            timer.invalidate()
            if state == 3 {
                self?.tell("搜索完成", "打开菜单栏的 5G → 运营商，从列表里选择。")
            } else {
                self?.tell("搜索没有成功", "可以过一会儿再试一次。")
            }
        }
        RunLoop.main.add(watch, forMode: .common)
    }

    // value: "auto" or a network's number, checked here. The kernel's value now and the note for the next start, both as root.
    func setNetwork(_ value: String, prompt: String) {
        guard value == "auto" || isNetworkNumber(value) else { return }
        let note = "/Library/Preferences/org.surface.cell operator"
        let keep = value == "auto" ? "(/usr/bin/defaults delete \(note) 2>/dev/null || true)" : "/usr/bin/defaults write \(note) -string \(value)"
        let command = "/usr/sbin/sysctl kern.surface_cell_operator=\(value) && \(keep)"
        let source = "do shell script \"\(command)\" with prompt \"\(prompt)\" with administrator privileges"
        var failure: NSDictionary?
        _ = NSAppleScript(source: source)?.executeAndReturnError(&failure)
        if let failure = failure {
            let code = (failure[NSAppleScript.errorNumber] as? NSNumber)?.intValue ?? 0
            if code != -128 { tell("没有切换成功", "5G 还没准备好，或者上一次切换还没结束。过一会儿再试。") }       // -128: cancelled
            return
        }
        let until = Date().addingTimeInterval(150)                  // the modem has two minutes for it
        let watch = Timer(timeInterval: 5, repeats: true) { [weak self] timer in
            let (_, _, choice) = networkNow()
            if (choice == 1 || choice == 2) && Date() < until { return }
            timer.invalidate()
            if choice == 3 {
                self?.tell("已切换", value == "auto" ? "已改回自动选择运营商。" : "已手动选择运营商 \(value)。如果它不是你的本网，要打开“漫游时也使用数据”才能上网。")
            } else {
                self?.tell("没有切换成功", "模块没有接受这次选择，可以换一个运营商或改回自动选择。")
            }
            self?.look()
        }
        RunLoop.main.add(watch, forMode: .common)
    }

    @objc func chooseAutomatic(_ sender: NSMenuItem) {
        setNetwork("auto", prompt: "改回自动选择运营商。")
    }

    @objc func chooseNetwork(_ sender: NSMenuItem) {
        guard sender.tag >= 0, sender.tag < gNetworksFound.count else { return }
        let number = gNetworksFound[sender.tag].id
        setNetwork(number, prompt: "手动选择运营商 \(number)。下次开机仍然保持，直到改回自动选择。")
    }
}
