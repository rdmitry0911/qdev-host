// The app's line to the host: a Unix stream socket to uniq-vgpu-gpumond (broker.swift), the one process in the guest that
// owns the virtio-serial port. One JSON object a line, the host's own protocol: {"id":N,"op":"stats"} out, {"re":N,...}
// back. Foundation only (no AppKit), so the native test drives this very class (test/broker/main.swift).
// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

let defaultSocketPath = "/var/run/org.uniq-vgpu.gpumon.sock"

/// Connects a Unix stream socket to `path` (blocking connect: a local socket answers at once); -1 when nobody listens.
func connectUnix(_ path: String) -> Int32 {
    let fd = socket(AF_UNIX, SOCK_STREAM, 0)
    guard fd >= 0 else { return -1 }
    var addr = sockaddr_un()
    addr.sun_family = sa_family_t(AF_UNIX)
    let cap = MemoryLayout.size(ofValue: addr.sun_path)
    guard path.utf8.count < cap else { close(fd); return -1 }
    withUnsafeMutableBytes(of: &addr.sun_path) { p in
        p.copyBytes(from: path.utf8)
        p[path.utf8.count] = 0
    }
    addr.sun_len = UInt8(MemoryLayout<sockaddr_un>.size)
    let r = withUnsafePointer(to: &addr) {
        $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
    }
    guard r == 0 else { close(fd); return -1 }
    var one: Int32 = 1
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
    _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
    _ = fcntl(fd, F_SETFD, FD_CLOEXEC)
    return fd
}

/// Writes all of `d` to a non-blocking fd: a full buffer is retried for at most 100 ms; false when it stays full or fails.
func writeAll(_ fd: Int32, _ d: Data) -> Bool {
    var off = 0, tries = 0
    while off < d.count {
        let n = d.withUnsafeBytes { Darwin.write(fd, $0.baseAddress! + off, d.count - off) }
        if n > 0 { off += n; continue }
        if n < 0 && errno == EINTR { continue }
        guard n < 0, errno == EAGAIN, tries < 20 else { return false }
        tries += 1; usleep(5_000)
    }
    return true
}

final class Port {
    let path: String
    private let reply: DispatchQueue
    private let q = DispatchQueue(label: "org.uniq-vgpu.gpumon.port")
    private var fd: Int32 = -1
    private var source: DispatchSourceRead?
    private var buf = Data()
    private var seq = 0
    private var waiting: [Int: ([String: Any]) -> Void] = [:]

    /// Answers come on `reply` (the app: the main queue).
    init(path: String = defaultSocketPath, reply: DispatchQueue = .main) {
        self.path = path; self.reply = reply
    }

    private func open() -> Bool {
        if fd >= 0 { return true }
        let f = connectUnix(path)
        guard f >= 0 else { return false }
        fd = f
        buf.removeAll()
        let s = DispatchSource.makeReadSource(fileDescriptor: f, queue: q)
        s.setEventHandler { [weak self] in self?.readable() }
        s.setCancelHandler { close(f) }
        source = s
        s.resume()
        return true
    }

    private func drop() {
        source?.cancel(); source = nil; fd = -1
        let w = waiting; waiting = [:]
        for f in w.values { reply.async { f(["ok": false, "error": "no_broker"]) } }
    }

    private func readable() {
        guard fd >= 0 else { return }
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
            reply.async { f(m) }
        }
        if buf.count > 1 << 20 { buf.removeAll() }
    }

    /// The answer comes on the reply queue; none in `timeout` seconds: error "no_host"; no broker: "no_broker".
    /// Never blocks the caller. A lost connection is made again at the next question.
    func ask(_ m: [String: Any], timeout: Double, _ done: @escaping ([String: Any]) -> Void) {
        q.async {
            self.seq += 1
            let id = self.seq
            var m = m; m["id"] = id
            self.waiting[id] = done
            guard self.open(), var d = try? JSONSerialization.data(withJSONObject: m) else {
                if let f = self.waiting.removeValue(forKey: id) { self.reply.async { f(["ok": false, "error": "no_broker"]) } }
                return
            }
            d.append(10)
            if !writeAll(self.fd, d) {
                self.drop()
                return
            }
            self.q.asyncAfter(deadline: .now() + timeout) {
                if let f = self.waiting.removeValue(forKey: id) { self.reply.async { f(["ok": false, "error": "no_host"]) } }
            }
        }
    }
}
