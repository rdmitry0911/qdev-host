// Native test of contract GPUMON-BROKER-01 (FIX-CANDIDATE-GPUMON-MULTIUSER-BROKER-20261226): production Broker
// (broker.swift) and Port (port.swift) objects, the broker on a temporary Unix socket, the "port" a pty whose slave the
// broker opens through a symlink (raw + TIOCEXCL, as the virtio tty) and whose master plays the host exporter with the
// host's line protocol ({"id":N,"op":"stats"} -> {"re":N,"ok":true,...}). Boundary double: the pty stands in for the
// AppleVirtIOConsole tty and the fake host for pve/uniq-vgpu-gpumon; this is no VM or host evidence.
// Built and run by `make test` on the macOS build guest (top-level code: the file must be main.swift).
// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

var failures = 0
func check(_ ok: Bool, _ what: String, line: Int = #line) {
    print("\(ok ? "PASS" : "FAIL") \(what)" + (ok ? "" : " (line \(line))"))
    if !ok { failures += 1 }
}

// MARK: the fake host on a pty master

final class FakeHost {
    let master: Int32
    let slavePath: String
    private let lock = NSLock()
    private var _questions: [[String: Any]] = []
    private var _lines: [String] = []
    var silent = false          // read questions, answer nothing
    var delay: useconds_t = 0   // answer after this many microseconds
    private var counter = 0
    private var running = true
    private var thread: Thread?

    init() {
        master = posix_openpt(O_RDWR | O_NOCTTY)
        precondition(master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0, "pty")
        slavePath = String(cString: ptsname(master))
        let t = Thread { [unowned self] in self.loop() }
        thread = t
        t.start()
    }

    var questions: [[String: Any]] { lock.lock(); defer { lock.unlock() }; return _questions }
    var lines: [String] { lock.lock(); defer { lock.unlock() }; return _lines }

    private func loop() {
        var buf = Data()
        var b = [UInt8](repeating: 0, count: 4096)
        while true {
            lock.lock(); let r = running; lock.unlock()
            if !r { return }
            var p = pollfd(fd: master, events: Int16(POLLIN), revents: 0)
            if poll(&p, 1, 50) <= 0 { continue }
            let n = read(master, &b, b.count)
            if n <= 0 { if n < 0 && errno == EAGAIN { continue }; usleep(20_000); continue }
            buf.append(contentsOf: b[0..<n])
            while let nl = buf.firstIndex(of: 10) {
                let line = buf.subdata(in: buf.startIndex..<nl)
                buf = buf.subdata(in: (nl + 1)..<buf.endIndex)
                let text = String(decoding: line, as: UTF8.self).trimmingCharacters(in: .whitespacesAndNewlines)
                if text.isEmpty { continue }
                lock.lock(); _lines.append(text); lock.unlock()
                guard let m = (try? JSONSerialization.jsonObject(with: Data(text.utf8))) as? [String: Any] else { continue }
                lock.lock(); _questions.append(m); let s = silent; let d = delay; lock.unlock()
                if s { continue }
                if d > 0 { usleep(d) }
                counter += 1
                var r: [String: Any] = ["re": m["id"] ?? NSNull(), "ok": true, "v": 1, "n": counter, "gpu": ["busy": counter % 100]]
                if m["op"] as? String != "stats" { r = ["re": m["id"] ?? NSNull(), "ok": false, "error": "op"] }
                var d2 = try! JSONSerialization.data(withJSONObject: r); d2.append(10)
                _ = d2.withUnsafeBytes { write(master, $0.baseAddress!, d2.count) }
            }
        }
    }

    func set(silent s: Bool) { lock.lock(); silent = s; lock.unlock() }
    func set(delay d: useconds_t) { lock.lock(); delay = d; lock.unlock() }

    func close() {
        lock.lock(); running = false; lock.unlock()
        usleep(100_000)
        Darwin.close(master)
    }
}

// MARK: helpers

let dir = NSTemporaryDirectory() + "gpumon-broker-test-\(getpid())"
try! FileManager.default.createDirectory(atPath: dir, withIntermediateDirectories: true)
let sock = dir + "/b.sock"
let devLink = dir + "/port"
func point(_ target: String) {
    unlink(devLink)
    precondition(symlink(target, devLink) == 0, "symlink")
}

let replyQ = DispatchQueue(label: "test.reply")
/// One question through a production Port; waits for its answer (or fails after `wait` s).
func ask(_ p: Port, op: String = "stats", timeout: Double = 2, wait: Double = 5) -> [String: Any]? {
    let sem = DispatchSemaphore(value: 0)
    var out: [String: Any]?
    p.ask(["op": op], timeout: timeout) { r in out = r; sem.signal() }
    return sem.wait(timeout: .now() + wait) == .success ? out : nil
}
func ok(_ r: [String: Any]?) -> Bool { r?["ok"] as? Bool == true }
func err(_ r: [String: Any]?) -> String { r?["error"] as? String ?? (r == nil ? "<none>" : "<ok>") }
func n(_ r: [String: Any]?) -> Int { r?["n"] as? Int ?? -1 }

var host = FakeHost()
point(host.slavePath)
var broker = Broker(socketPath: sock, devicePath: devLink, hostTimeout: 1)
var logs: [String] = []
let logLock = NSLock()
broker.log = { s in logLock.lock(); logs.append(s); logLock.unlock() }
try! broker.start()

// T1 two concurrent clients, several rounds: each gets its own answers and sees the host's counter move (updates)
let a = Port(path: sock, reply: replyQ), b = Port(path: sock, reply: replyQ)
var seenA: [Int] = [], seenB: [Int] = []
for _ in 0..<5 {
    let g = DispatchGroup()
    var ra: [String: Any]?, rb: [String: Any]?
    g.enter(); a.ask(["op": "stats"], timeout: 2) { ra = $0; g.leave() }
    g.enter(); b.ask(["op": "stats"], timeout: 2) { rb = $0; g.leave() }
    _ = g.wait(timeout: .now() + 5)
    if ok(ra) { seenA.append(n(ra)) }
    if ok(rb) { seenB.append(n(rb)) }
    usleep(50_000)
}
check(seenA.count == 5 && seenB.count == 5, "T1 both clients got 5 of 5 answers (A \(seenA), B \(seenB))")
check(Set(seenA).count >= 4 && Set(seenB).count >= 4, "T1 both clients saw the host's data change across rounds")
check(host.questions.allSatisfy { $0["op"] as? String == "stats" && $0["id"] is Int }, "T1 the host got only {\"id\":N,\"op\":\"stats\"}")

// T2 coalescing: questions that arrive while one is out share its answer; the host sees one question
host.set(delay: 300_000)
let before = host.questions.count
let ports = (0..<4).map { _ in Port(path: sock, reply: replyQ) }
let g2 = DispatchGroup()
var r2: [[String: Any]?] = Array(repeating: nil, count: 4)
let r2lock = NSLock()
for (i, p) in ports.enumerated() {
    g2.enter(); p.ask(["op": "stats"], timeout: 2) { r in r2lock.lock(); r2[i] = r; r2lock.unlock(); g2.leave() }
    usleep(20_000)
}
_ = g2.wait(timeout: .now() + 5)
host.set(delay: 0)
let asked2 = host.questions.count - before
check(r2.allSatisfy { ok($0) }, "T2 four clients all answered (\(r2.map { err($0) }))")
check(asked2 == 1, "T2 one host question for four overlapping client questions (host saw \(asked2))")
check(Set(r2.map { n($0) }).count == 1, "T2 the four share the one host answer")

// T3 other ops: answered "op" by the broker, never seen by the host
let before3 = host.lines.count
let r3 = ask(a, op: "detach")
usleep(100_000)
check(!ok(r3) && err(r3) == "op", "T3 non-stats op answered error op (got \(err(r3)))")
check(host.lines.count == before3, "T3 the host saw nothing of it")
// a raw client sending junk and a missing op
let raw = connectUnix(sock)
_ = writeAll(raw, Data("not json\n{\"id\":7}\n".utf8))
usleep(200_000)
var rb3 = [UInt8](repeating: 0, count: 4096)
let rn3 = read(raw, &rb3, rb3.count)
let rawText = rn3 > 0 ? String(decoding: rb3[0..<rn3], as: UTF8.self) : ""
check(rawText.contains("\"error\":\"json\"") && rawText.contains("\"error\":\"op\"") && rawText.contains("\"re\":7"),
      "T3 junk answered json, a missing op answered op with its id")
close(raw)

// T4 a client disconnects with a question out; the other is still served; the first comes back
host.set(delay: 400_000)
let c = Port(path: sock, reply: replyQ)
let rawq = connectUnix(sock)
_ = writeAll(rawq, Data("{\"id\":99,\"op\":\"stats\"}\n".utf8))
usleep(50_000)
close(rawq)                                         // gone while its question is out
let r4 = ask(c)
host.set(delay: 0)
check(ok(r4), "T4 the other client answered after one vanished mid-question (got \(err(r4)))")
let rawq2 = connectUnix(sock)
_ = writeAll(rawq2, Data("{\"id\":100,\"op\":\"stats\"}\n".utf8))
var p4 = pollfd(fd: rawq2, events: Int16(POLLIN), revents: 0)
_ = poll(&p4, 1, 3000)
var b4 = [UInt8](repeating: 0, count: 65536)
let n4 = read(rawq2, &b4, b4.count)
check(n4 > 0 && String(decoding: b4[0..<max(n4, 0)], as: UTF8.self).contains("\"re\":100"), "T4 a reconnected client is served with its id")
close(rawq2)
usleep(100_000)
check(broker.stats().clients == 7, "T4 vanished clients are gone from the broker: 7 Port connections left (\(broker.stats().clients))")

// T5 broker restart: down -> no_broker; a crashed broker's socket file is replaced; clients recover by themselves
broker.stop(unlinkSocket: false)                    // as a crash: the socket file stays
let r5a = ask(a)
check(err(r5a) == "no_broker", "T5 broker down: no_broker (got \(err(r5a)))")
check(FileManager.default.fileExists(atPath: sock), "T5 the stale socket file is there")
broker = Broker(socketPath: sock, devicePath: devLink, hostTimeout: 1)
broker.log = { s in logLock.lock(); logs.append(s); logLock.unlock() }
var started = true
do { try broker.start() } catch { started = false; print("start: \(error)") }
check(started, "T5 a new broker starts over the stale socket file")
let r5b = ask(a), r5c = ask(b)
check(ok(r5b) && ok(r5c), "T5 both clients recover without a restart of their own (\(err(r5b)), \(err(r5c)))")
let second = Broker(socketPath: sock, devicePath: devLink)
var refused = false
do { try second.start() } catch Broker.StartError.alreadyRunning { refused = true } catch {}
check(refused, "T5 a second broker refuses a live socket")

// T9 exclusivity is a qualification HOLD here, not a case: a macOS pty slave ignores TIOCEXCL (build guest probe
// 2026-12-26: open, TIOCEXCL = 0, a second open by the same non-root user succeeds), so this double cannot show it. The real
// AppleVirtIOConsole tty does refuse a second opener (VM 104 2026-12-26: the second user's 0.3 app was locked out with the
// first holding the port); the 0.4 rollout gate checks it on VM 104 (a non-root open of the port fails with EBUSY).
print("HOLD T9 TIOCEXCL exclusivity: not observable on a pty; VM 104 rollout gate")

// T6 host silent: no_host after the timeout; then answers again
host.set(silent: true)
let t6 = Date()
let r6 = ask(a, timeout: 5)
let dt6 = Date().timeIntervalSince(t6)
host.set(silent: false)
check(err(r6) == "no_host" && dt6 >= 0.9 && dt6 < 3, "T6 silent host: no_host after \(String(format: "%.2f", dt6)) s (got \(err(r6)))")
let r6b = ask(a)
check(ok(r6b), "T6 the next question is answered again (got \(err(r6b)))")

// T8 host end of file (pty master closed): the broker drops the port; a new port behind the same path is opened
let opens8 = broker.stats().deviceOpens
host.close()
usleep(300_000)
let r8a = ask(a)
check(!ok(r8a), "T8 host gone: an error, not a hang (got \(err(r8a)))")
host = FakeHost()
point(host.slavePath)
let r8b = ask(a)
check(ok(r8b), "T8 a new host behind the same path answers (got \(err(r8b)))")
check(broker.stats().deviceOpens > opens8, "T8 the broker opened the port again (\(opens8) -> \(broker.stats().deviceOpens))")

// T7 no port: no_port; logged once, not per question
logLock.lock(); let logsBefore7 = logs.count; logLock.unlock()
point(dir + "/absent")
host.close()
usleep(300_000)
_ = ask(a)                                          // notices EOF of the old port
let r7 = ask(a), r7b = ask(a)
check(err(r7) == "no_port" && err(r7b) == "no_port", "T7 absent port: no_port (got \(err(r7)), \(err(r7b)))")
logLock.lock(); let absentLogs = logs[logsBefore7...].filter { $0.contains("No such file") }.count; logLock.unlock()
check(absentLogs == 1, "T7 the absent port is logged once (\(absentLogs))")

broker.stop()
check(!FileManager.default.fileExists(atPath: sock), "stop removes the socket file")
print(failures == 0 ? "ALL PASS GPUMON-BROKER-01" : "\(failures) FAIL GPUMON-BROKER-01")
exit(failures == 0 ? 0 : 1)
