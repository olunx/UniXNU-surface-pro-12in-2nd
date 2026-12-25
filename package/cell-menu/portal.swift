// SPDX-License-Identifier: BSD-2-Clause-Patent
// The login page of a Wi-Fi network (round 91). The system's own assistant did not open one on this machine (build 0cd59d3: joined, an address,
// traffic both ways, and the assistant never started). So after every new address of en0 this asks Apple's test page the way the system
// does, over en0 only: "Success" means the internet is open; any other answer comes from the network's login page. Then, if the system's assistant
// is not there after some seconds, the page is opened in the owner's browser, once for each connection. Nothing is typed, sent or kept but that
// one request; the result, without a name or an address, goes to /private/tmp/surface-portal.txt for tools/build-wifi-log.py's job.
import AppKit
import Darwin

private enum Answer: String {
    case open = "the internet is open", login = "a login page answers", silent = "no answer", unresolved = "the name is not found"
}

final class Portal {
    static let shared = Portal()
    private static let host = "captive.apple.com", path = "/hotspot-detect.html", notes = "/private/tmp/surface-portal.txt"
    private var last: UInt32 = 0, connection = 0, lines: [String] = []

    func start() {
        try? FileManager.default.removeItem(atPath: Portal.notes)
        let every = Timer(timeInterval: 4, repeats: true) { [weak self] _ in self?.look() }
        RunLoop.main.add(every, forMode: .common)
    }

    // en0's own IPv4 address, 0 without one. Addresses the machine gives itself (169.254) are none.
    private func address() -> UInt32 {
        var list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0 else { return 0 }
        defer { freeifaddrs(list) }
        var entry = list
        while let one = entry {
            entry = one.pointee.ifa_next
            guard let found = one.pointee.ifa_addr, found.pointee.sa_family == sa_family_t(AF_INET), String(cString: one.pointee.ifa_name) == "en0" else { continue }
            let value = found.withMemoryRebound(to: sockaddr_in.self, capacity: 1) { UInt32(bigEndian: $0.pointee.sin_addr.s_addr) }
            if value >> 16 != 0xa9fe { return value }
        }
        return 0
    }

    private func look() {
        let now = address()
        if now == last { return }
        last = now
        connection += 1
        if now == 0 { return }
        let mine = connection
        note("connection \(mine): an address")
        ask(mine, 1)
    }

    private func ask(_ mine: Int, _ turn: Int) {
        DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + (turn == 1 ? 3 : 6)) { [weak self] in
            let (answer, code) = Portal.probe()
            DispatchQueue.main.async {
                guard let self = self, self.connection == mine else { return }
                self.note("connection \(mine), question \(turn): \(answer.rawValue)" + (code > 0 ? " (\(code))" : ""))
                switch answer {
                case .open: break
                case .login: self.show(mine)
                case .silent, .unresolved: if turn < 5 { self.ask(mine, turn + 1) }
                }
            }
        }
    }

    private func assistant() -> Bool {
        return NSWorkspace.shared.runningApplications.contains { $0.bundleIdentifier == "com.apple.CaptiveNetworkAssistant" }
    }

    private func show(_ mine: Int) {
        DispatchQueue.main.asyncAfter(deadline: .now() + 6) { [weak self] in
            guard let self = self, self.connection == mine else { return }
            if self.assistant() { self.note("connection \(mine): the system's assistant is there"); return }
            guard let page = URL(string: "http://" + Portal.host + Portal.path) else { return }
            self.note("connection \(mine): the page is opened in the browser: \(NSWorkspace.shared.open(page) ? "yes" : "no")")
        }
    }

    private func note(_ words: String) {
        lines.append(words)
        if lines.count > 40 { lines.removeFirst() }
        try? (lines.joined(separator: "\n") + "\n").write(toFile: Portal.notes, atomically: true, encoding: .utf8)
    }

    // One plain request, bound to en0, so that an answer over 5G is not taken for the network's.
    private static func probe() -> (Answer, Int) {
        var hints = addrinfo()
        hints.ai_family = AF_INET
        hints.ai_socktype = SOCK_STREAM
        var found: UnsafeMutablePointer<addrinfo>?
        guard getaddrinfo(host, "80", &hints, &found) == 0, let target = found else { return (.unresolved, 0) }
        defer { freeaddrinfo(found) }
        let handle = socket(AF_INET, SOCK_STREAM, 0)
        guard handle >= 0 else { return (.silent, 0) }
        defer { close(handle) }
        var index = if_nametoindex("en0"), on: Int32 = 1
        var limit = timeval(tv_sec: 6, tv_usec: 0)
        guard index != 0, setsockopt(handle, IPPROTO_IP, IP_BOUND_IF, &index, socklen_t(MemoryLayout<UInt32>.size)) == 0 else { return (.silent, 0) }
        _ = setsockopt(handle, SOL_SOCKET, SO_NOSIGPIPE, &on, socklen_t(MemoryLayout<Int32>.size))
        _ = setsockopt(handle, SOL_SOCKET, SO_RCVTIMEO, &limit, socklen_t(MemoryLayout<timeval>.size))
        _ = setsockopt(handle, SOL_SOCKET, SO_SNDTIMEO, &limit, socklen_t(MemoryLayout<timeval>.size))
        _ = fcntl(handle, F_SETFL, O_NONBLOCK)
        if connect(handle, target.pointee.ai_addr, target.pointee.ai_addrlen) != 0 {
            guard errno == EINPROGRESS else { return (.silent, 0) }
            var wait = pollfd(fd: handle, events: Int16(POLLOUT), revents: 0)
            guard poll(&wait, 1, 6000) == 1 else { return (.silent, 0) }
            var failure: Int32 = 0
            var size = socklen_t(MemoryLayout<Int32>.size)
            guard getsockopt(handle, SOL_SOCKET, SO_ERROR, &failure, &size) == 0, failure == 0 else { return (.silent, 0) }
        }
        _ = fcntl(handle, F_SETFL, 0)
        let request = Array("GET \(path) HTTP/1.0\r\nHost: \(host)\r\nUser-Agent: CaptiveNetworkSupport\r\nConnection: close\r\n\r\n".utf8)
        guard send(handle, request, request.count, 0) == request.count else { return (.silent, 0) }
        var all: [UInt8] = [], part = [UInt8](repeating: 0, count: 4096)
        while all.count < 65536 {
            let count = recv(handle, &part, part.count, 0)
            if count <= 0 { break }
            all += part[0..<count]
        }
        let text = String(decoding: all, as: UTF8.self)
        guard text.hasPrefix("HTTP/") else { return (.silent, 0) }
        let words = text.prefix(32).split(separator: " ")
        let code = words.count > 1 ? Int(words[1]) ?? 0 : 0
        if code >= 500 { return (.silent, code) }
        return (code == 200 && text.contains("<BODY>Success</BODY>") ? .open : .login, code)
    }
}
