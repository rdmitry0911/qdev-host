// uniq-vgpu-gpumon.app: the host GPU's load in the menu bar, whole and for this guest (pve/uniq-vgpu-gpumon).
// Asks uniq-vgpu-gpumon on the host once a second through the virtio-serial port org.uniq-vgpu.gpumon, which macOS shows
// as /dev/cu.org.uniq-vgpu.gpumon; one JSON object a line. Read-only: it never sends anything but {"op":"stats"}.
// SPDX-License-Identifier: GPL-2.0-or-later
import AppKit

let devicePath = ProcessInfo.processInfo.environment["UVGPU_GPUMON_PORT"] ?? "/dev/cu.org.uniq-vgpu.gpumon"
let russian = Locale.preferredLanguages.first?.hasPrefix("ru") ?? false
func T(_ ru: String, _ en: String) -> String { russian ? ru : en }

// MARK: the host's port

final class Port {
    private let q = DispatchQueue(label: "org.uniq-vgpu.gpumon.port")
    private var fd: Int32 = -1
    private var source: DispatchSourceRead?
    private var buf = Data()
    private var seq = 0
    private var waiting: [Int: ([String: Any]) -> Void] = [:]

    var exists: Bool { FileManager.default.fileExists(atPath: devicePath) }

    private func open() -> Bool {
        if fd >= 0 { return true }
        let f = Darwin.open(devicePath, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC)
        guard f >= 0 else { return false }
        var t = termios()
        // One reader at a time: another user's copy of the app may have it.
        guard ioctl(f, TIOCEXCL) == 0, tcgetattr(f, &t) == 0 else { close(f); return false }
        cfmakeraw(&t)
        t.c_cflag |= tcflag_t(CLOCAL | CREAD)
        tcsetattr(f, TCSANOW, &t)
        fd = f
        buf.removeAll()
        let s = DispatchSource.makeReadSource(fileDescriptor: f, queue: q)
        s.setEventHandler { [weak self] in self?.readable() }
        s.setCancelHandler { close(f) }
        source = s
        s.resume()
        _ = write(Data("\n".utf8))      // ends whatever a former writer left half written
        return true
    }

    private func drop() {
        source?.cancel(); source = nil; fd = -1
        let w = waiting; waiting = [:]
        for f in w.values { DispatchQueue.main.async { f(["ok": false, "error": "no_host"]) } }
    }

    private func readable() {
        var b = [UInt8](repeating: 0, count: 65536)
        let n = read(fd, &b, b.count)
        if n < 0 && (errno == EAGAIN || errno == EINTR) { return }
        guard n > 0 else { drop(); return }
        buf.append(contentsOf: b[0..<n])
        while let nl = buf.firstIndex(of: 10) {
            let line = buf.subdata(in: buf.startIndex..<nl)
            buf = buf.subdata(in: (nl + 1)..<buf.endIndex)
            guard let m = (try? JSONSerialization.jsonObject(with: line)) as? [String: Any],
                  let re = m["re"] as? Int, let f = waiting.removeValue(forKey: re) else { continue }
            DispatchQueue.main.async { f(m) }
        }
        if buf.count > 1 << 20 { buf.removeAll() }
    }

    private func write(_ d: Data) -> Bool {
        var off = 0, tries = 0
        while off < d.count {
            let n = d.withUnsafeBytes { Darwin.write(fd, $0.baseAddress! + off, d.count - off) }
            if n > 0 { off += n; continue }
            if errno == EINTR { continue }
            guard errno == EAGAIN, tries < 20 else { return false }
            tries += 1; usleep(5_000)
        }
        return true
    }

    /// The answer comes on the main queue; none in `timeout` seconds: error "no_host". Never blocks the caller.
    func ask(_ m: [String: Any], timeout: Double, _ done: @escaping ([String: Any]) -> Void) {
        q.async {
            self.seq += 1
            let id = self.seq
            var m = m; m["id"] = id
            self.waiting[id] = done
            guard self.open(), var d = try? JSONSerialization.data(withJSONObject: m) else {
                if let f = self.waiting.removeValue(forKey: id) { DispatchQueue.main.async { f(["ok": false, "error": "no_port"]) } }
                return
            }
            d.append(10)
            if !self.write(d) {
                self.drop()
                return
            }
            self.q.asyncAfter(deadline: .now() + timeout) {
                if let f = self.waiting.removeValue(forKey: id) { DispatchQueue.main.async { f(["ok": false, "error": "no_host"]) } }
            }
        }
    }
}

// MARK: formatting

func num(_ v: Any?) -> Double? {
    if let d = v as? Double { return d }
    if let i = v as? Int { return Double(i) }
    if let n = v as? NSNumber { return n.doubleValue }
    return nil
}

func pct(_ v: Any?) -> String { num(v).map { String(format: "%.0f%%", $0) } ?? "n/a" }

func bytes(_ v: Any?) -> String? {
    guard let b = num(v) else { return nil }
    return ByteCountFormatter.string(fromByteCount: Int64(b), countStyle: .memory)
}

func engines(_ v: Any?) -> String? {
    guard let e = v as? [String: Any], !e.isEmpty else { return nil }
    return e.keys.sorted().map { "\($0) \(pct(e[$0]))" }.joined(separator: ", ")
}

// MARK: the menu

final class App: NSObject, NSApplicationDelegate, NSMenuDelegate {
    private let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    private let menu = NSMenu()
    private let port = Port()
    private var last: [String: Any]?
    private var lastAt: Date?
    private var problem: String?
    private var asking = false
    private var paused = false
    private var timer: Timer?

    func applicationDidFinishLaunching(_ n: Notification) {
        item.button?.toolTip = T("Загрузка GPU хоста", "The host GPU's load")
        menu.delegate = self
        menu.autoenablesItems = false
        item.menu = menu
        // No questions to the host while nobody can see the answer.
        let ws = NSWorkspace.shared.notificationCenter
        ws.addObserver(self, selector: #selector(screensOff), name: NSWorkspace.screensDidSleepNotification, object: nil)
        ws.addObserver(self, selector: #selector(screensOff), name: NSWorkspace.sessionDidResignActiveNotification, object: nil)
        ws.addObserver(self, selector: #selector(screensOn), name: NSWorkspace.screensDidWakeNotification, object: nil)
        ws.addObserver(self, selector: #selector(screensOn), name: NSWorkspace.sessionDidBecomeActiveNotification, object: nil)
        let t = Timer(timeInterval: 1, repeats: true) { [weak self] _ in self?.refresh() }
        RunLoop.main.add(t, forMode: .common)       // menus track the mouse in their own run-loop mode
        timer = t
        // Nothing resizes the item while AppKit lays it out for the first time (VM 104, macOS 26.7.3, R1 re-run 2026-12-25:
        // "It's not legal to call -layoutSubtreeIfNeeded on a view which is already being laid out", 115 ms after launch,
        // amid the item's first scene updates). The first title waits for the next turn of the main loop, after the item
        // is installed; the first question waits for the timer's first tick, because its answer widens the title.
        DispatchQueue.main.async { [weak self] in self?.title() }
    }

    @objc private func screensOff() { paused = true }
    @objc private func screensOn() { paused = false; refresh() }

    private var menuOpen = false
    func menuWillOpen(_ m: NSMenu) { menuOpen = true; rebuild() }
    func menuDidClose(_ m: NSMenu) { menuOpen = false }

    private func refresh() {
        guard !asking, !paused else { return }
        asking = true
        port.ask(["op": "stats"], timeout: 2) { [weak self] r in
            guard let self else { return }
            self.asking = false
            if r["ok"] as? Bool == true {
                self.last = r; self.lastAt = Date(); self.problem = nil
            } else {
                switch r["error"] as? String ?? "" {
                case "no_port": self.problem = self.port.exists ? T("Порт занят другой программой", "Another program has the port")
                                                                : T("Нет порта \(devicePath)", "No port \(devicePath)")
                case "no_host": self.problem = T("Хост не отвечает", "The host does not answer")
                case "no_vm": self.problem = T("Хост не знает эту VM", "The host does not know this VM")
                case "no_data": self.problem = T("Хост ещё собирает данные", "The host has no sample yet")
                default: self.problem = T("Ошибка хоста: ", "Host error: ") + (r["error"] as? String ?? "?")
                }
                // An old sample stays in the menu for a while; the title goes grey at once.
                if let at = self.lastAt, Date().timeIntervalSince(at) > 10 { self.last = nil }
            }
            self.title()
            if self.menuOpen { self.rebuild() }
        }
    }

    private func title() {
        let size = NSFont.menuBarFont(ofSize: 0).pointSize
        let font = NSFont.monospacedDigitSystemFont(ofSize: size, weight: .regular)
        var s = "GPU n/a"
        let fresh = problem == nil && last != nil
        if fresh, let r = last {
            let g = r["gpu"] as? [String: Any], me = r["me"] as? [String: Any]
            // figure spaces keep the width steady from 0 % to 100 %, so the menu bar does not shift every second
            func p(_ v: Any?) -> String {
                guard let x = num(v) else { return "n/a" }
                let d = String(format: "%.0f", x)
                return String(repeating: "\u{2007}", count: max(0, 3 - d.count)) + d + "%"
            }
            s = "GPU \(p(g?["busy"])) | \(T("я", "me")) \(p(me?["busy"]))"
        }
        item.button?.attributedTitle = NSAttributedString(string: s, attributes: [
            .font: font, .foregroundColor: fresh ? NSColor.labelColor : NSColor.disabledControlTextColor])
        item.button?.appearsDisabled = !fresh
    }

    // The menu as rows: rebuilt only when a row changed, so an open menu does not flicker without a reason.
    private enum Row: Equatable { case header(String), note(String, Int), separator, quit }
    private var rows: [Row] = [], shown: [Row] = []

    private func note(_ s: String, indent: Int = 0) { rows.append(.note(s, indent)) }

    private func rebuild() {
        rows = []
        compose()
        guard rows != shown else { return }
        shown = rows
        menu.removeAllItems()
        for r in rows {
            switch r {
            case .header(let s): menu.addItem(.header(s))
            case .separator: menu.addItem(.separator())
            case .quit: menu.addItem(NSMenuItem(title: T("Завершить", "Quit"), action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q"))
            case .note(let s, let indent):
                let i = NSMenuItem(title: s, action: nil, keyEquivalent: "")
                i.isEnabled = false
                i.indentationLevel = indent
                menu.addItem(i)
            }
        }
    }

    private func compose() {
        if let p = problem { note(p) }
        if let r = last {
            let g = r["gpu"] as? [String: Any] ?? [:], me = r["me"] as? [String: Any] ?? [:]
            rows.append(.header(g["name"] as? String ?? T("GPU хоста", "Host GPU")))
            hostRows(g, r["others"] as? [String: Any])
            rows.append(.separator)
            let vm = r["vm"] as? [String: Any] ?? [:]
            rows.append(.header(T("Этот гость", "This guest") + " (VM \(vm["id"] as? String ?? "?") \(vm["name"] as? String ?? ""))"))
            guestRows(me)
            if let rest = r["gpus"] as? [[String: Any]], !rest.isEmpty {
                rows.append(.separator)
                rows.append(.header(T("Другие GPU хоста", "The host's other GPUs")))
                for o in rest { note("\(o["name"] as? String ?? o["key"] as? String ?? "?"): \(pct(o["busy"]))", indent: 1) }
            }
            rows.append(.separator)
            let ago = lastAt.map { Int(Date().timeIntervalSince($0)) } ?? 0
            note(T("Хост \(r["host"] as? String ?? "?"), обновлено \(ago) с назад", "Host \(r["host"] as? String ?? "?"), updated \(ago) s ago"))
        } else if problem == nil {
            note(T("Запрашиваю…", "Asking…"))
        }
        rows.append(.separator)
        rows.append(.quit)
    }

    private func hostRows(_ g: [String: Any], _ others: [String: Any]?) {
        var load = T("Загрузка: ", "Load: ") + pct(g["busy"])
        // amdgpu: the driver's busy counter and the clients' job time can differ (an APU: 43 % vs 14 %); show both
        if let s = num(g["busy_sysfs"]), let f = num(g["busy_fdinfo"]), abs(s - f) >= 5 {
            load += T(" (счётчик драйвера \(pct(s)), задания клиентов \(pct(f)))", " (driver counter \(pct(s)), clients' jobs \(pct(f)))")
        }
        note(load, indent: 1)
        if let e = engines(g["engines"]) { note(T("Блоки: ", "Engines: ") + e, indent: 1) }
        if num(g["mem_busy"]) != nil { note(T("Загрузка памяти: ", "Memory load: ") + pct(g["mem_busy"]), indent: 1) }
        if let u = bytes(g["vram_used"]), let t = bytes(g["vram_total"]) { note("VRAM: \(u) / \(t)", indent: 1) }
        if let u = bytes(g["gtt_used"]), let t = bytes(g["gtt_total"]) { note("GTT: \(u) / \(t)", indent: 1) }
        if let c = num(g["clock_mhz"]) {
            let mx = num(g["clock_max_mhz"]).map { String(format: " / %.0f", $0) } ?? ""
            note(T("Частота: ", "Clock: ") + String(format: "%.0f", c) + mx + T(" МГц", " MHz"), indent: 1)
        }
        if let c = num(g["mem_clock_mhz"]) { note(T("Частота памяти: ", "Memory clock: ") + String(format: "%.0f", c) + T(" МГц", " MHz"), indent: 1) }
        if let temps = g["temps"] as? [String: Any], !temps.isEmpty {
            let s = temps.keys.sorted().compactMap { k in num(temps[k]).map { String(format: "\(k) %.0f °C", $0) } }.joined(separator: ", ")
            note(T("Температура: ", "Temperature: ") + s, indent: 1)
        }
        if let p = num(g["power_w"]) {
            let cap = num(g["power_cap_w"]).map { String(format: " / %.0f W", $0) } ?? ""
            note(T("Мощность: ", "Power: ") + String(format: "%.1f W", p) + cap, indent: 1)
        }
        if let f = num(g["fan_pct"]) { note(T("Вентилятор: ", "Fan: ") + String(format: "%.0f%%", f), indent: 1) }
        if let f = num(g["fan_rpm"]) { note(T("Вентилятор: ", "Fan: ") + String(format: T("%.0f об/мин", "%.0f rpm"), f), indent: 1) }
        if num(g["enc"]) != nil || num(g["dec"]) != nil {
            note(T("Видео: кодирование \(pct(g["enc"])), декодирование \(pct(g["dec"]))",
                   "Video: encode \(pct(g["enc"])), decode \(pct(g["dec"]))"), indent: 1)
        }
        if let o = others, num(o["busy"]) != nil {
            note(T("Другие гости и хост: ", "Other guests and the host: ") + pct(o["busy"]), indent: 1)
            for x in o["guests"] as? [[String: Any]] ?? [] {
                note("VM \(x["id"] as? String ?? "?") \(x["name"] as? String ?? ""): \(pct(x["busy"]))", indent: 2)
            }
        }
    }

    private func guestRows(_ me: [String: Any]) {
        var load = T("Загрузка: ", "Load: ") + pct(me["busy"])
        if let s = num(me["share"]) { load += T(String(format: " (%.0f%% всей работы GPU)", s), String(format: " (%.0f%% of all GPU work)", s)) }
        note(load, indent: 1)
        if let e = engines(me["engines"]) { note(T("Блоки: ", "Engines: ") + e, indent: 1) }
        let mem = [("VRAM", me["vram"]), ("GTT", me["gtt"]), (T("Память", "Memory"), me["mem"])].compactMap { k, v in bytes(v).map { "\(k) \($0)" } }
        if !mem.isEmpty { note(mem.joined(separator: ", "), indent: 1) }
        for d in me["displays"] as? [[String: Any]] ?? [] {
            let dev = d["dev"] as? String ?? "?", slot = (d["slot"] as? Int).map { $0 > 0 ? " #\($0)" : "" } ?? ""
            let mode = (d["mode"] as? String).map { " \($0)" } ?? ""
            note(T("Экран ", "Display ") + "\(dev)\(slot)\(mode): " + (num(d["fps"]).map { String(format: T("%.0f кадр/с", "%.0f fps"), $0) } ?? "n/a"), indent: 1)
        }
        if let c = num(me["cpu_pct"]) { note(T("CPU хоста (процесс устройства): ", "Host CPU (device process): ") + String(format: "%.0f%%", c), indent: 1) }
        if let i = num(me["irqs_s"]) { note(T("Прерывания: ", "Interrupts: ") + String(format: T("%.0f/с", "%.0f/s"), i), indent: 1) }
    }
}

extension NSMenuItem {
    static func header(_ s: String) -> NSMenuItem {
        if #available(macOS 14.0, *) { return NSMenuItem.sectionHeader(title: s) }
        let i = NSMenuItem(title: s, action: nil, keyEquivalent: "")
        i.isEnabled = false
        return i
    }
}

let app = NSApplication.shared
let delegate = App()
app.delegate = delegate
app.setActivationPolicy(.accessory)
app.run()
