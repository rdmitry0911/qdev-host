// uniq-vgpu-gpumond: the system LaunchDaemon org.uniq-vgpu.gpumond (root). Owns /dev/cu.org.uniq-vgpu.gpumon and serves
// every user's uniq-vgpu-gpumon.app on /var/run/org.uniq-vgpu.gpumon.sock (broker.swift, contract GPUMON-BROKER-01).
// Environment: UVGPU_GPUMON_PORT (device path), UVGPU_GPUMON_SOCKET (socket path). SIGTERM: closes and removes the socket.
// SPDX-License-Identifier: GPL-2.0-or-later
import Foundation

signal(SIGPIPE, SIG_IGN)
let env = ProcessInfo.processInfo.environment
let broker = Broker(socketPath: env["UVGPU_GPUMON_SOCKET"] ?? defaultSocketPath,
                    devicePath: env["UVGPU_GPUMON_PORT"] ?? "/dev/cu.org.uniq-vgpu.gpumon")
do {
    try broker.start()
} catch {
    broker.log("cannot start: \(error)")
    exit(1)
}
broker.log("serving \(broker.socketPath) for \(broker.devicePath)")
signal(SIGTERM, SIG_IGN)
let term = DispatchSource.makeSignalSource(signal: SIGTERM, queue: .main)
term.setEventHandler {
    broker.stop()
    exit(0)
}
term.resume()
dispatchMain()
