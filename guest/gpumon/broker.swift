// uniq-vgpu-gpumond's core: the one owner of the virtio-serial port org.uniq-vgpu.gpumon in the guest, shared by every
// user's uniq-vgpu-gpumon.app (contract GPUMON-BROKER-01, FIX-CANDIDATE-GPUMON-MULTIUSER-BROKER-20261226).
// The port is a single byte stream with one host peer, and macOS gives it one tty; a per-session app owning it locks every
// other user out (VM 104 2026-12-26: the second user's menu said "GPU n/a"). The broker runs as root in the system domain,
// opens the port on demand (raw, TIOCEXCL), listens on a Unix stream socket, and speaks the host's own line protocol to its
// clients: {"id":N,"op":"stats"} in, the host's {"re":N,...} out with each client's own N.
//   - Only {"op":"stats"} reaches the host; any other op is answered {"ok":false,"error":"op"} here (read-only, as before).
//   - Questions coalesce: while one host question is out, later ones wait for its answer; one host reply goes to every
//     waiter. The host sees at most one question at a time however many users there are.
//   - Host silent for `hostTimeout` s: "no_host" to the waiters. Port absent: "no_port"; held by another opener: "port_busy".
//     EOF or a read error on the port drops it (waiters get "no_host"); the next question opens it again.
//   - A client that disconnects loses its waiters; a client whose socket stays full for 100 ms is dropped.
// Foundation only; all state lives on one serial queue.
// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

final class Broker {
    let socketPath: String
    let devicePath: String
    let hostTimeout: Double
    let maxClients: Int
    var log: (String) -> Void = { FileHandle.standardError.write(Data(("uniq-vgpu-gpumond: " + $0 + "\n").utf8)) }

    private let q = DispatchQueue(label: "org.uniq-vgpu.gpumond")
    private var listener: DispatchSourceRead?
    private var listenFd: Int32 = -1

    private final class Client {
        let fd: Int32
        var source: DispatchSourceRead?
        var buf = Data()
        init(fd: Int32) { self.fd = fd }
    }
    private var clients: [Int32: Client] = [:]

    private var dev: Int32 = -1
    private var devSource: DispatchSourceRead?
    private var devBuf = Data()
    private var lastDevError = ""

    private var nextId = 0
    private var inflight: Int?
    private var waiters: [(fd: Int32, id: Any)] = []

    // counters for the native test; read through stats()
    private var hostQuestions = 0
    private var rejected = 0
    private var deviceOpens = 0

    init(socketPath: String = defaultSocketPath, devicePath: String = "/dev/cu.org.uniq-vgpu.gpumon",
         hostTimeout: Double = 2, maxClients: Int = 64) {
        self.socketPath = socketPath; self.devicePath = devicePath
        self.hostTimeout = hostTimeout; self.maxClients = maxClients
    }

    enum StartError: Error { case alreadyRunning, socket(String) }

    /// Binds the socket (mode 0666). A socket file nobody answers on (a crashed broker's) is replaced; a live one is not.
    func start() throws {
        try q.sync {
            var st = stat()
            if lstat(socketPath, &st) == 0 {
                guard (st.st_mode & S_IFMT) == S_IFSOCK else { throw StartError.socket("\(socketPath) exists and is not a socket") }
                let probe = connectUnix(socketPath)
                if probe >= 0 { close(probe); throw StartError.alreadyRunning }
                unlink(socketPath)
            }
            let fd = socket(AF_UNIX, SOCK_STREAM, 0)
            guard fd >= 0 else { throw StartError.socket("socket: \(String(cString: strerror(errno)))") }
            var addr = sockaddr_un()
            addr.sun_family = sa_family_t(AF_UNIX)
            guard socketPath.utf8.count < MemoryLayout.size(ofValue: addr.sun_path) else {
                close(fd); throw StartError.socket("path too long")
            }
            withUnsafeMutableBytes(of: &addr.sun_path) { p in
                p.copyBytes(from: socketPath.utf8); p[socketPath.utf8.count] = 0
            }
            addr.sun_len = UInt8(MemoryLayout<sockaddr_un>.size)
            let r = withUnsafePointer(to: &addr) {
                $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { bind(fd, $0, socklen_t(MemoryLayout<sockaddr_un>.size)) }
            }
            guard r == 0, chmod(socketPath, 0o666) == 0, listen(fd, 16) == 0 else {
                let e = String(cString: strerror(errno)); close(fd); throw StartError.socket("bind/listen \(socketPath): \(e)")
            }
            _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
            _ = fcntl(fd, F_SETFD, FD_CLOEXEC)
            listenFd = fd
            let s = DispatchSource.makeReadSource(fileDescriptor: fd, queue: q)
            s.setEventHandler { [weak self] in self?.accept() }
            s.setCancelHandler { close(fd) }
            listener = s
            s.resume()
        }
    }

    /// Closes everything. `unlinkSocket: false` leaves the socket file behind, as a crash would.
    func stop(unlinkSocket: Bool = true) {
        q.sync {
            listener?.cancel(); listener = nil
            if unlinkSocket && listenFd >= 0 { unlink(socketPath) }
            listenFd = -1
            for c in clients.values { c.source?.cancel() }
            clients.removeAll()
            dropDevice(reason: nil)
        }
    }

    func stats() -> (hostQuestions: Int, rejected: Int, deviceOpens: Int, clients: Int) {
        q.sync { (hostQuestions, rejected, deviceOpens, clients.count) }
    }

    // MARK: clients

    private func accept() {
        while true {
            let fd = Darwin.accept(listenFd, nil, nil)
            if fd < 0 { return }                                   // EAGAIN: no more pending
            guard clients.count < maxClients else { close(fd); continue }
            var one: Int32 = 1
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, socklen_t(MemoryLayout<Int32>.size))
            _ = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK)
            _ = fcntl(fd, F_SETFD, FD_CLOEXEC)
            let c = Client(fd: fd)
            let s = DispatchSource.makeReadSource(fileDescriptor: fd, queue: q)
            s.setEventHandler { [weak self] in self?.clientReadable(fd) }
            s.setCancelHandler { close(fd) }
            c.source = s
            clients[fd] = c
            s.resume()
        }
    }

    private func dropClient(_ fd: Int32) {
        guard let c = clients.removeValue(forKey: fd) else { return }
        c.source?.cancel()
        waiters.removeAll { $0.fd == fd }
    }

    private func clientReadable(_ fd: Int32) {
        guard let c = clients[fd] else { return }
        var b = [UInt8](repeating: 0, count: 65536)
        let n = read(fd, &b, b.count)
        if n < 0 && (errno == EAGAIN || errno == EINTR) { return }
        guard n > 0 else { dropClient(fd); return }
        c.buf.append(contentsOf: b[0..<n])
        while let nl = c.buf.firstIndex(of: 10) {
            let line = c.buf.subdata(in: c.buf.startIndex..<nl)
            c.buf = c.buf.subdata(in: (nl + 1)..<c.buf.endIndex)
            guard clients[fd] != nil else { return }
            question(fd, line)
        }
        if c.buf.count > 1 << 16 { dropClient(fd) }               // no line end in 64 KiB: not our protocol
    }

    private func send(_ fd: Int32, _ m: [String: Any]) {
        guard var d = try? JSONSerialization.data(withJSONObject: m) else { return }
        d.append(10)
        if !writeAll(fd, d) { dropClient(fd) }
    }

    private func question(_ fd: Int32, _ line: Data) {
        guard !line.isEmpty else { return }
        guard let m = (try? JSONSerialization.jsonObject(with: line)) as? [String: Any] else {
            rejected += 1; send(fd, ["re": NSNull(), "ok": false, "error": "json"]); return
        }
        let id = m["id"] ?? NSNull()
        guard m["op"] as? String == "stats" else {
            rejected += 1; send(fd, ["re": id, "ok": false, "error": "op"]); return
        }
        waiters.append((fd, id))
        if inflight == nil { askHost() }
    }

    private func answer(_ r: [String: Any]) {
        let w = waiters; waiters = []
        for (fd, id) in w where clients[fd] != nil {
            var m = r; m["re"] = id
            send(fd, m)
        }
    }

    // MARK: the port

    private func openDevice() -> Bool {
        if dev >= 0 { return true }
        let f = open(devicePath, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC)
        guard f >= 0 else {
            let e = errno
            noteDevice(e == EBUSY ? "port_busy" : "no_port", "open \(devicePath): \(String(cString: strerror(e)))")
            return false
        }
        var t = termios()
        guard ioctl(f, TIOCEXCL) == 0, tcgetattr(f, &t) == 0 else {
            let e = errno; close(f)
            noteDevice(e == EBUSY ? "port_busy" : "no_port", "TIOCEXCL/tcgetattr \(devicePath): \(String(cString: strerror(e)))")
            return false
        }
        cfmakeraw(&t)
        t.c_cflag |= tcflag_t(CLOCAL | CREAD)
        tcsetattr(f, TCSANOW, &t)
        dev = f
        devBuf.removeAll()
        deviceOpens += 1
        let s = DispatchSource.makeReadSource(fileDescriptor: f, queue: q)
        s.setEventHandler { [weak self] in self?.deviceReadable() }
        s.setCancelHandler { close(f) }
        devSource = s
        s.resume()
        _ = writeAll(f, Data("\n".utf8))                          // ends whatever a former writer left half written
        if lastDevError != "" { log("\(devicePath) open again") }
        lastDevError = ""
        return true
    }

    private var devErrorCode = "no_port"
    private func noteDevice(_ code: String, _ text: String) {
        devErrorCode = code
        if text != lastDevError { log(text) }                     // a state change is logged once, not every second
        lastDevError = text
    }

    private func dropDevice(reason: String?) {
        devSource?.cancel(); devSource = nil; dev = -1
        inflight = nil
        if let r = reason {
            log(r)
            lastDevError = r
            answer(["ok": false, "error": "no_host"])
        } else {
            waiters = []
        }
    }

    private func askHost() {
        guard openDevice() else { answer(["ok": false, "error": devErrorCode]); return }
        nextId += 1
        let bid = nextId
        var d = (try? JSONSerialization.data(withJSONObject: ["id": bid, "op": "stats"])) ?? Data()
        d.append(10)
        guard writeAll(dev, d) else { dropDevice(reason: "write \(devicePath) failed: \(String(cString: strerror(errno)))"); return }
        inflight = bid
        hostQuestions += 1
        q.asyncAfter(deadline: .now() + hostTimeout) { [weak self] in
            guard let self, self.inflight == bid else { return }
            self.inflight = nil
            self.answer(["ok": false, "error": "no_host"])
        }
    }

    private func deviceReadable() {
        guard dev >= 0 else { return }
        var b = [UInt8](repeating: 0, count: 65536)
        let n = read(dev, &b, b.count)
        if n < 0 && (errno == EAGAIN || errno == EINTR) { return }
        guard n > 0 else {
            dropDevice(reason: n == 0 ? "\(devicePath): end of file" : "read \(devicePath): \(String(cString: strerror(errno)))")
            return
        }
        devBuf.append(contentsOf: b[0..<n])
        while let nl = devBuf.firstIndex(of: 10) {
            let line = devBuf.subdata(in: devBuf.startIndex..<nl)
            devBuf = devBuf.subdata(in: (nl + 1)..<devBuf.endIndex)
            guard let m = (try? JSONSerialization.jsonObject(with: line)) as? [String: Any],
                  let re = m["re"] as? Int, re == inflight else { continue }   // late or foreign lines are dropped
            inflight = nil
            answer(m)
        }
        if devBuf.count > 1 << 20 { devBuf.removeAll() }
    }
}
