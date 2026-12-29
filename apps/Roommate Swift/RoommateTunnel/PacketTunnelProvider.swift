import Foundation
import Network
import NetworkExtension
import RoommateCore
import os

/// The packet tunnel: runs the Roommate client (C++) on its own thread and connects it to the
/// system's packet flow. The app talks to it with provider messages (see TunnelMessage).
final class PacketTunnelProvider: NEPacketTunnelProvider {
    private let logger = Logger(subsystem: "roommate", category: "tunnel")
    private let lock = NSLock()

    private var tunnel: OpaquePointer?
    private var thread: Thread?
    private let finished = DispatchSemaphore(value: 0)
    private var startCompletion: ((Error?) -> Void)?
    private var stopping = false
    private var reading = false
    private var serverName = "roommate"
    private var monitor: NWPathMonitor?
    private var lastPath: String?

    // What the app asks for; guarded by lock.
    private var lastStatus = Data("{}".utf8)
    private struct Heard {
        var status = Data("null".utf8)
        var catalog = Data("null".utf8)
        var ways = Data("null".utf8)
    }
    private var servers: [String: Heard] = [:]
    private var recentLog: [String] = []

    // MARK: - Lifecycle

    override func startTunnel(options: [String: NSObject]?, completionHandler: @escaping (Error?) -> Void) {
        guard let proto = protocolConfiguration as? NETunnelProviderProtocol else {
            completionHandler(TunnelError.message("No profile. Import one in the Roommate app."))
            return
        }
        let saved = SavedServer.all(in: proto.providerConfiguration)
        guard saved.contains(where: \.on) else {
            completionHandler(TunnelError.message(saved.isEmpty ? "No profile. Import one in the Roommate app."
                                                                : "No server is on. Turn one on in the Roommate app."))
            return
        }
        // The system wants an address here; with several servers there is not one.
        let used = saved.filter(\.on)
        serverName = used.count == 1 ? proto.serverAddress ?? "127.0.0.1" : "127.0.0.1"

        var error: UnsafeMutablePointer<CChar>?
        // What the servers' lists hold is kept here for the times when a server cannot be reached.
        let lists = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first?
            .appendingPathComponent("Lists").path
        let created = withCServers(saved) {
            rm_tunnel_create_several($0, $1, lists, callbacks(), serverCallbacks(), &error)
        }
        guard let created else {
            completionHandler(TunnelError.message(take(error) ?? "The profile is not valid."))
            return
        }
        lock.locked {
            tunnel = created
            startCompletion = completionHandler
        }

        let thread = Thread { [weak self] in self?.run(created) }
        thread.name = "roommate.tunnel"
        thread.stackSize = 1 << 20
        self.thread = thread
        thread.start()
        watchNetwork()
    }

    override func stopTunnel(with reason: NEProviderStopReason, completionHandler: @escaping () -> Void) {
        lock.locked { stopping = true }
        monitor?.cancel()
        monitor = nil
        guard lock.locked({ tunnel != nil }) else {
            completionHandler()
            return
        }
        withTunnel { rm_tunnel_stop($0) }
        // Wait for the client to close its connections before the system ends the process.
        DispatchQueue.global().async { [finished] in
            _ = finished.wait(timeout: .now() + 5)
            completionHandler()
        }
    }

    override func wake() {
        withTunnel { rm_tunnel_woke($0) }
    }

    private func run(_ t: OpaquePointer) {
        let code = rm_tunnel_run(t)
        let failure: Error? = code == 0 ? nil : TunnelEnd.error(code)
        let (pending, wasStopping) = lock.locked { () -> (((Error?) -> Void)?, Bool) in
            let p = startCompletion
            startCompletion = nil
            return (p, stopping)
        }
        lock.locked { tunnel = nil }
        rm_tunnel_free(t)
        finished.signal()
        if let pending {
            pending(failure ?? TunnelError.message("The tunnel stopped before it connected."))
        } else if !wasStopping {
            cancelTunnelWithError(failure)
        }
    }

    private func watchNetwork() {
        let monitor = NWPathMonitor()
        monitor.pathUpdateHandler = { [weak self] path in
            guard let self else { return }
            // Only real changes: the interface or the reachability, not every update. Tunnel
            // interfaces (type .other), this one included, don't count: ours appears right after
            // connecting and would make the client drop the connection it just made.
            let physical = path.availableInterfaces.filter { $0.type != .other }
            let key = "\(path.status)|" + physical.map(\.name).joined(separator: ",")
            let changed = self.lock.locked { () -> Bool in
                defer { self.lastPath = key }
                return self.lastPath != nil && self.lastPath != key
            }
            if changed, path.status == .satisfied {
                self.withTunnel { rm_tunnel_network_changed($0) }
            }
        }
        monitor.start(queue: DispatchQueue(label: "roommate.path"))
        self.monitor = monitor
    }

    // MARK: - App messages

    override func handleAppMessage(_ messageData: Data, completionHandler: ((Data?) -> Void)?) {
        guard let request = try? JSONDecoder().decode(TunnelMessage.self, from: messageData) else {
            completionHandler?(nil)
            return
        }
        switch request.command {
        case .select:
            let services = request.services ?? [], server = request.server ?? ""
            withTunnel { t in withCStrings(services) { rm_tunnel_select_on(t, server, $0, services.count) } }
            completionHandler?(snapshot())
        case .arrange:
            let order = request.order ?? []
            let takeOver = order.map { Int32($0.takesOver ? 1 : 0) }
            withTunnel { t in withCStrings(order.map(\.server)) { rm_tunnel_arrange(t, $0, takeOver, order.count) } }
            completionHandler?(snapshot())
        case .status:
            completionHandler?(snapshot())
        }
    }

    private func snapshot() -> Data {
        lock.locked {
            var out = Data("{\"status\":".utf8)
            out.append(lastStatus)
            out.append(Data(",\"servers\":{".utf8))
            // The ids are letters, digits and "-".
            for (i, s) in servers.enumerated() {
                out.append(Data("\(i == 0 ? "" : ",")\"\(s.key)\":{\"status\":".utf8))
                out.append(s.value.status)
                out.append(Data(",\"catalog\":".utf8))
                out.append(s.value.catalog)
                out.append(Data(",\"ways\":".utf8))
                out.append(s.value.ways)
                out.append(Data("}".utf8))
            }
            out.append(Data("},\"log\":".utf8))
            out.append((try? JSONEncoder().encode(recentLog)) ?? Data("[]".utf8))
            out.append(Data("}".utf8))
            return out
        }
    }

    // MARK: - Callbacks from the client (on the tunnel thread)

    private func callbacks() -> rm_callbacks {
        var cb = rm_callbacks()
        cb.context = Unmanaged.passUnretained(self).toOpaque()
        cb.write_packets = { ctx, packets, count in
            guard let ctx, let packets else { return }
            Unmanaged<PacketTunnelProvider>.fromOpaque(ctx).takeUnretainedValue().write(packets, count)
        }
        cb.apply_network = { ctx, json in
            guard let ctx, let json else { return 1 }
            return Unmanaged<PacketTunnelProvider>.fromOpaque(ctx).takeUnretainedValue()
                .applyNetwork(Data(String(cString: json).utf8))
        }
        cb.status = { ctx, json in
            guard let ctx, let json else { return }
            Unmanaged<PacketTunnelProvider>.fromOpaque(ctx).takeUnretainedValue().status(Data(String(cString: json).utf8))
        }
        cb.log = { ctx, level, line in
            guard let ctx, let line else { return }
            Unmanaged<PacketTunnelProvider>.fromOpaque(ctx).takeUnretainedValue().log(level, String(cString: line))
        }
        return cb
    }

    private func serverCallbacks() -> rm_server_callbacks {
        var cb = rm_server_callbacks()
        cb.status = { PacketTunnelProvider.heard($0, $1, $2, \.status) { Data($0.utf8) } }
        cb.catalog = { PacketTunnelProvider.heard($0, $1, $2, \.catalog) { Data($0.utf8) } }
        cb.ways = { PacketTunnelProvider.heard($0, $1, $2, \.ways) { (try? JSONEncoder().encode($0)) ?? Data("null".utf8) } }
        return cb
    }

    private static func heard(_ ctx: UnsafeMutableRawPointer?, _ server: UnsafePointer<CChar>?,
                              _ text: UnsafePointer<CChar>?, _ what: WritableKeyPath<Heard, Data>,
                              _ json: (String) -> Data) {
        guard let ctx, let server, let text else { return }
        let me = Unmanaged<PacketTunnelProvider>.fromOpaque(ctx).takeUnretainedValue()
        let id = String(cString: server), data = json(String(cString: text))
        me.lock.locked { me.servers[id, default: Heard()][keyPath: what] = data }
    }

    private func write(_ packets: UnsafePointer<rm_packet>, _ count: Int) {
        var datas: [Data] = []
        var protocols: [NSNumber] = []
        datas.reserveCapacity(count)
        protocols.reserveCapacity(count)
        for i in 0..<count {
            let p = packets[i]
            guard let base = p.data, p.length > 0 else { continue }
            datas.append(Data(bytes: base, count: p.length))
            protocols.append(NSNumber(value: (base[0] >> 4) == 6 ? AF_INET6 : AF_INET))
        }
        if !datas.isEmpty {
            packetFlow.writePackets(datas, withProtocols: protocols)
        }
    }

    private func applyNetwork(_ json: Data) -> Int32 {
        guard let net = try? JSONDecoder().decode(NetworkJSON.self, from: json) else { return 1 }
        let settings = NEPacketTunnelNetworkSettings(tunnelRemoteAddress: serverName)
        settings.mtu = NSNumber(value: net.mtu)

        let v4 = NEIPv4Settings(addresses: [net.address], subnetMasks: [mask(net.prefix)])
        var routes = net.routes.map { NEIPv4Route(destinationAddress: $0.address, subnetMask: mask($0.prefix)) }
        // The DNS servers are reached through the tunnel, where the client answers or relays.
        routes += net.dns.map { NEIPv4Route(destinationAddress: $0, subnetMask: "255.255.255.255") }
        v4.includedRoutes = routes
        settings.ipv4Settings = v4

        if net.block_ipv6 {
            let v6 = NEIPv6Settings(addresses: [net.address6.isEmpty ? "fd00:726d::2" : net.address6],
                                    networkPrefixLengths: [128])
            v6.includedRoutes = [NEIPv6Route.default()]
            settings.ipv6Settings = v6
        } else if !net.address6.isEmpty {
            // iOS ignores an address with a longer prefix than 120.
            let v6 = NEIPv6Settings(addresses: [net.address6], networkPrefixLengths: [120])
            v6.includedRoutes = net.routes6.map {
                NEIPv6Route(destinationAddress: $0.address, networkPrefixLength: NSNumber(value: $0.prefix))
            }
            settings.ipv6Settings = v6
        }
        if !net.dns.isEmpty {
            let dns = NEDNSSettings(servers: net.dns)
            dns.matchDomains = [""]
            settings.dnsSettings = dns
        }

        let done = DispatchSemaphore(value: 0)
        var failed: Error?
        setTunnelNetworkSettings(settings) { error in
            failed = error
            done.signal()
        }
        done.wait()
        if let failed {
            logger.error("network settings: \(failed.localizedDescription, privacy: .public)")
            return 1
        }
        startReading()
        return 0
    }

    private func status(_ json: Data) {
        let status = try? JSONDecoder().decode(StatusJSON.self, from: json)
        let pending = lock.locked { () -> ((Error?) -> Void)? in
            lastStatus = json
            guard status?.state == "connected" else { return nil }
            let p = startCompletion
            startCompletion = nil
            return p
        }
        switch status?.state {
        case "connected": reasserting = false
        case "reconnecting": reasserting = true
        default: break
        }
        pending?(nil)
    }

    private func log(_ level: Int32, _ line: String) {
        switch level {
        case 3: logger.error("\(line, privacy: .public)")
        case 2: logger.warning("\(line, privacy: .public)")
        case 0: logger.debug("\(line, privacy: .public)")
        default: logger.info("\(line, privacy: .public)")
        }
        guard level > 0 else { return }
        let stamp = ISO8601DateFormatter.string(from: Date(), timeZone: .current, formatOptions: [.withTime, .withColonSeparatorInTime])
        lock.locked {
            recentLog.append("\(stamp) \(line)")
            if recentLog.count > 200 { recentLog.removeFirst(recentLog.count - 200) }
        }
    }

    // MARK: - Packets from the system

    private func startReading() {
        let first = lock.locked { () -> Bool in
            defer { reading = true }
            return !reading
        }
        if first { readLoop() }
    }

    private func readLoop() {
        packetFlow.readPackets { [weak self] packets, _ in
            guard let self else { return }
            if !packets.isEmpty {
                self.withTunnel { t in withPackets(packets) { rm_tunnel_inbound(t, $0, packets.count) } }
            }
            if !self.lock.locked({ self.stopping }) {
                self.readLoop()
            }
        }
    }

    /// Runs body with the live tunnel, under the lock, so that it is not freed meanwhile. The body
    /// must not take the lock itself.
    private func withTunnel(_ body: (OpaquePointer) -> Void) {
        lock.locked {
            if let tunnel { body(tunnel) }
        }
    }

    private func mask(_ prefix: Int) -> String {
        let bits: UInt32 = prefix <= 0 ? 0 : ~UInt32(0) << UInt32(32 - min(prefix, 32))
        return [24, 16, 8, 0].map { String((bits >> UInt32($0)) & 0xff) }.joined(separator: ".")
    }
}

// MARK: - Helpers

extension NSLock {
    func locked<R>(_ body: () throws -> R) rethrows -> R {
        lock()
        defer { unlock() }
        return try body()
    }
}

enum TunnelError: LocalizedError {
    case message(String)
    var errorDescription: String? {
        switch self {
        case .message(let m): return m
        }
    }
}

private struct NetworkJSON: Decodable {
    struct Route: Decodable {
        let address: String
        let prefix: Int
    }
    let address: String
    let prefix: Int
    let mtu: Int
    let dns: [String]
    let routes: [Route]
    let address6: String
    let routes6: [Route]
    let block_ipv6: Bool
}

private struct StatusJSON: Decodable {
    let state: String
}

/// Takes ownership of a string the core returned.
private func take(_ s: UnsafeMutablePointer<CChar>?) -> String? {
    guard let s else { return nil }
    defer { rm_string_free(s) }
    return String(cString: s)
}

private func withPackets(_ packets: [Data], _ body: (UnsafePointer<rm_packet>?) -> Void) {
    // Data has no stable address outside withUnsafeBytes: copy the batch into one buffer.
    let total = packets.reduce(0) { $0 + $1.count }
    guard total > 0 else { return }
    var buffer = [UInt8](repeating: 0, count: total)
    var list: [rm_packet] = []
    list.reserveCapacity(packets.count)
    buffer.withUnsafeMutableBufferPointer { buf in
        var offset = 0
        for p in packets {
            _ = p.copyBytes(to: UnsafeMutableBufferPointer(rebasing: buf[offset..<offset + p.count]))
            list.append(rm_packet(data: UnsafePointer(buf.baseAddress! + offset), length: p.count))
            offset += p.count
        }
        list.withUnsafeBufferPointer { body($0.baseAddress) }
    }
}
