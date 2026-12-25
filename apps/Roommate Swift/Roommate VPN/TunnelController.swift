import Combine
import Foundation
import NetworkExtension

/// Owns the app's VPN configuration (one, named Roommate) and talks to the running tunnel.
@MainActor
final class TunnelController: ObservableObject {
    enum Phase: Equatable {
        case loading, noProfile, disconnected, connecting, connected, reconnecting, disconnecting
    }

    @Published private(set) var phase: Phase = .loading
    @Published private(set) var config: TunnelConfiguration?
    @Published private(set) var summary: ProfileSummary?
    @Published private(set) var snapshot: TunnelSnapshot?
    @Published private(set) var connectedSince: Date?
    @Published var lastError: String?
    /// Why the VPN turned itself off. `login`: the server did not accept the profile.
    struct Ended: Equatable { var text: String; var login: Bool }
    @Published var ended: Ended?
    /// Asking the server what it offers, with the VPN off; and why that did not work.
    @Published private(set) var asking = false
    @Published private(set) var askError: String?

    private var manager: NETunnelProviderManager?
    private var statusObserver: NSObjectProtocol?
    private var poller: Task<Void, Never>?
    private var restartAfterStop = false
    /// Switched off here: "disconnecting" is shown until the system says it is off.
    private var stopping = false
    /// When the server last answered, so that moving between tabs does not ask again.
    private var askedAt: Date?
    /// A new profile is being saved: what the running tunnel says is about the old one.
    private var importing = false

    init() {
        Task { await load() }
    }

    // MARK: - Reading

    func load() async {
        do {
            let managers = try await NETunnelProviderManager.loadAllFromPreferences()
            let mine = managers.first { ($0.protocolConfiguration as? NETunnelProviderProtocol)?.providerBundleIdentifier == tunnelBundleID }
            attach(mine)
        } catch {
            lastError = error.localizedDescription
            attach(nil)
        }
    }

    private func attach(_ m: NETunnelProviderManager?) {
        manager = m
        if let statusObserver { NotificationCenter.default.removeObserver(statusObserver) }
        statusObserver = nil
        let proto = m?.protocolConfiguration as? NETunnelProviderProtocol
        config = TunnelConfiguration(provider: proto?.providerConfiguration)
        summary = config.flatMap { try? Core.check($0.profile, ways: $0.ways).get() }
        if config != nil && summary == nil {
            // Nothing works with a profile the core cannot read: start again with a new one.
            config = nil
            lastError = "The saved profile cannot be read. Add a new import link."
        }
        if let m {
            statusObserver = NotificationCenter.default.addObserver(
                forName: .NEVPNStatusDidChange, object: m.connection, queue: .main
            ) { [weak self] _ in
                MainActor.assumeIsolated { self?.statusChanged() }
            }
        }
        statusChanged()
    }

    private func statusChanged() {
        guard let manager, config != nil else {
            stopping = false
            phase = .noProfile
            stopPolling()
            return
        }
        let status = manager.connection.status
        let wasOn = [.connecting, .connected, .reconnecting].contains(phase)
        if status == .disconnected || status == .invalid { stopping = false }
        switch status {
        case _ where stopping: phase = .disconnecting
        case .connected:
            phase = .connected
            connectedSince = manager.connection.connectedDate
        case .connecting: phase = .connecting
        case .reasserting: phase = .reconnecting
        case .disconnecting: phase = .disconnecting
        case .disconnected, .invalid:
            phase = .disconnected
            connectedSince = nil
        @unknown default: phase = .disconnected
        }
        if [.connected, .connecting, .reasserting].contains(status) {
            startPolling()
        } else {
            stopPolling()
        }
        if status == .disconnected, restartAfterStop {
            restartAfterStop = false
            connect()
        } else if status == .disconnected, wasOn {
            Task { await learnWhyEnded(manager.connection) }
        }
    }

    /// The VPN went off without this app asking for it: the system keeps the reason, if there was one.
    private func learnWhyEnded(_ connection: NEVPNConnection) async {
        let error: NSError? = await withCheckedContinuation { done in
            connection.fetchLastDisconnectError { done.resume(returning: $0 as NSError?) }
        }
        guard let error, phase == .disconnected else { return }
        ended = Ended(text: error.localizedDescription, login: TunnelEnd.isLogin(error))
    }

    private func startPolling() {
        guard poller == nil else { return }
        poller = Task { [weak self] in
            while !Task.isCancelled {
                await self?.refresh()
                try? await Task.sleep(nanoseconds: 1_500_000_000)
            }
        }
    }

    private func stopPolling() {
        poller?.cancel()
        poller = nil
    }

    func refresh() async {
        guard let s = await send(TunnelMessage(command: .status)) else { return }
        snapshot = s
        await learn(ServerOffer(ways: s.ways, catalog: s.catalog))
    }

    /// Asks the server what it offers without turning the VPN on. While it is on, the tunnel tells.
    func ask(again: Bool = false) async {
        guard phase == .disconnected, !asking, let c = config else { return }
        if !again, let askedAt, Date().timeIntervalSince(askedAt) < 60 { return }
        asking = true
        askError = nil
        let answer = await Core.ask(c)
        asking = false
        // The profile was replaced or removed meanwhile: the answer is about the old one.
        guard config?.profile == c.profile else { return await ask(again: true) }
        switch answer {
        case .success(let offer):
            askedAt = Date()
            await learn(offer)
        case .failure(let e):
            askError = e.message
        }
    }

    /// Keeps what the server said it offers, for the settings and the next connections.
    private func learn(_ offer: ServerOffer) async {
        guard !importing, !restartAfterStop, var c = config, let s = summary else { return }
        var server = s.server
        if let ways = offer.ways, ways != c.ways, case .success(let fresh) = Core.check(c.profile, ways: ways) {
            // The way in use now stays the choice, also when the server has more of them.
            if c.way == nil { c.way = way }
            c.ways = ways
            server = fresh.server
        }
        if let catalog = offer.catalog { c.catalog = catalog }
        if c != config { await save(c, server: server) }
    }

    private func send(_ message: TunnelMessage) async -> TunnelSnapshot? {
        guard let session = manager?.connection as? NETunnelProviderSession,
              let data = try? JSONEncoder().encode(message) else { return nil }
        let reply: Data? = await withCheckedContinuation { done in
            do {
                try session.sendProviderMessage(data) { done.resume(returning: $0) }
            } catch {
                done.resume(returning: nil)
            }
        }
        return reply.flatMap { try? JSONDecoder().decode(TunnelSnapshot.self, from: $0) }
    }

    // MARK: - Changing

    /// Imports a profile (the client.toml text, or a roommate://import/ link) and saves it as the
    /// VPN configuration. The choices made for an earlier profile are reset.
    func importProfile(_ input: String) async {
        let trimmed = input.trimmingCharacters(in: .whitespacesAndNewlines)
        var text = trimmed
        if trimmed.hasPrefix("roommate://") {
            switch Core.profile(fromLink: trimmed) {
            case .success(let t): text = t
            case .failure(let e):
                lastError = e.message
                return
            }
        }
        switch Core.check(text) {
        case .failure(let e):
            lastError = e.message
        case .success(let s):
            lastError = nil
            importing = true
            defer { importing = false }
            snapshot = nil
            ended = nil
            askedAt = nil
            askError = nil
            await save(TunnelConfiguration(profile: text), server: s.server, reconnect: true)
        }
    }

    func setRouting(_ r: TunnelConfiguration.Routing) async {
        guard var c = config, let s = summary else { return }
        c.routing = r.rawValue == s.routing ? nil : r
        await save(c, server: s.server, reconnect: true)
    }

    /// What goes through Roommate: the user's choice, or the profile's.
    var routing: TunnelConfiguration.Routing {
        config?.routing ?? summary.flatMap { TunnelConfiguration.Routing(rawValue: $0.routing) } ?? .listed
    }

    /// How TCP connections travel: the user's choice, or the profile's; streams only when the server has them.
    var path: TunnelConfiguration.Path {
        if summary?.offers?.streams == false { return .tunnel }
        return config?.path ?? summary.flatMap { TunnelConfiguration.Path(rawValue: $0.path) } ?? .streams
    }

    func setPath(_ p: TunnelConfiguration.Path) async {
        guard var c = config, let s = summary else { return }
        c.path = p
        await save(c, server: s.server, reconnect: true)
    }

    /// Whether QUIC is a choice now: the server offers it, and the way in in use can move to it.
    var offersQuic: Bool { way == .websocket && summary?.quic == true }

    func setQuic(_ on: Bool) async {
        guard var c = config, let s = summary else { return }
        c.quic = on
        await save(c, server: s.server, reconnect: true)
    }

    func setWay(_ w: TunnelConfiguration.Way) async {
        guard var c = config, let s = summary else { return }
        c.way = w
        await save(c, server: s.server, reconnect: true)
    }

    /// The server's ways in, as far as this device knows.
    var ways: [TunnelConfiguration.Way] {
        (summary?.ways ?? []).compactMap(TunnelConfiguration.Way.init(rawValue:))
    }

    /// Why Roommate does not connect. A first failure is not shown: the next attempt often works.
    var problem: String? {
        guard phase == .connecting || phase == .reconnecting, let s = snapshot?.status,
              let p = s.problem, !p.isEmpty, s.attempt ?? 0 >= 2 else { return nil }
        return p
    }

    /// Another way in to try, when the server has one.
    var otherWay: TunnelConfiguration.Way? { ways.first { $0 != way } }

    /// The way in in use: the user's choice while the server has it.
    var way: TunnelConfiguration.Way {
        if let chosen = config?.way, ways.contains(chosen) { return chosen }
        return summary.flatMap { TunnelConfiguration.Way(rawValue: $0.way) } ?? .reality
    }

    /// The services the server offers, as far as this device knows.
    var services: [ServiceCatalog.Service] { config?.catalog?.services ?? [] }

    /// The offered services that are on: the user's choice, or the server's defaults without one.
    var chosenServices: [String] {
        let chosen = Set(config?.services ?? summary?.services ?? [])
        return services.filter { chosen.isEmpty ? $0.selected : chosen.contains($0.id) }.map(\.id)
    }

    /// Turns services of the server on or off, for the next connections and, if connected, now.
    /// The last one stays on: an empty choice means the server's defaults.
    func setServices(_ ids: [String], on: Bool) async {
        guard var c = config, let s = summary else { return }
        let changed = Set(ids), before = Set(chosenServices)
        let chosen = services.map(\.id).filter { changed.contains($0) ? on : before.contains($0) }
        guard !chosen.isEmpty else { return }
        c.services = chosen
        await save(c, server: s.server)
        guard [.connected, .connecting, .reconnecting].contains(phase) else { return }
        if let fresh = await send(TunnelMessage(command: .select, services: chosen)) { snapshot = fresh }
    }

    func removeProfile() async {
        guard let manager else { return }
        manager.connection.stopVPNTunnel()
        do {
            try await manager.removeFromPreferences()
        } catch {
            lastError = error.localizedDescription
        }
        snapshot = nil
        ended = nil
        askedAt = nil
        askError = nil
        attach(nil)
    }

    private func save(_ c: TunnelConfiguration, server: String, reconnect: Bool = false) async {
        // At once, so that a change made while this one is being saved builds on it.
        config = c
        let m = manager ?? NETunnelProviderManager()
        let proto = NETunnelProviderProtocol()
        proto.providerBundleIdentifier = tunnelBundleID
        proto.serverAddress = server
        proto.providerConfiguration = c.provider
        m.protocolConfiguration = proto
        m.localizedDescription = "Roommate"
        m.isEnabled = true
        do {
            try await m.saveToPreferences()
            try await m.loadFromPreferences()
            let wasUp = [.connected, .connecting, .reasserting].contains(m.connection.status)
            attach(m)
            if reconnect && wasUp {
                restartAfterStop = true
                m.connection.stopVPNTunnel()
            }
        } catch {
            lastError = error.localizedDescription
            await load()
        }
    }

    // MARK: - Connecting

    func toggle() {
        switch phase {
        case .disconnected: connect()
        case .connected, .connecting, .reconnecting: disconnect()
        default: break
        }
    }

    func connect() {
        guard let manager else { return }
        // What the last session said is not about this one.
        snapshot = nil
        ended = nil
        Task {
            do {
                if !manager.isEnabled {
                    manager.isEnabled = true
                    try await manager.saveToPreferences()
                    try await manager.loadFromPreferences()
                }
                try manager.connection.startVPNTunnel()
            } catch {
                lastError = error.localizedDescription
            }
        }
    }

    func disconnect() {
        guard let manager else { return }
        stopping = true
        statusChanged()
        manager.connection.stopVPNTunnel()
    }

    private var tunnelBundleID: String {
        (Bundle.main.bundleIdentifier ?? "org.example.roommate") + ".tunnel"
    }
}
