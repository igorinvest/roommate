import Combine
import Foundation
import NetworkExtension
import RoommateCore
import SwiftUI

/// Owns the app's VPN configuration (one, named Roommate) and talks to the running tunnel.
@MainActor
final class TunnelController: ObservableObject {
    enum Phase: Equatable {
        case loading, noProfile, disconnected, connecting, connected, reconnecting, disconnecting
    }

    @Published private(set) var phase: Phase = .loading
    /// The first one in this order that has a site gets it.
    @Published private(set) var servers: [SavedServer] = []
    @Published private var summaries: [String: ProfileSummary] = [:]
    /// The server the settings are about.
    @Published var selectedID: String? { didSet { if selectedID != oldValue { askError = nil } } }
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
    /// When each server last answered, so that moving between tabs does not ask again.
    private var askedAt: [String: Date] = [:]
    /// A new profile is being saved: what the running tunnel says is about the old one.
    private var importing = false

    init() {
        Task { await load() }
    }

    // MARK: - The servers

    /// More would keep too much of the device busy; the core takes no more either. An iPhone gives a VPN little memory.
    #if os(macOS)
    static let mostOn = Int(RM_MOST_SERVERS)
    #else
    static let mostOn = 3
    #endif

    var selected: SavedServer? { servers.first { $0.id == selectedID } ?? servers.first }
    var config: TunnelConfiguration? { selected?.config }
    var summary: ProfileSummary? { selected.flatMap { summaries[$0.id] } }
    var using: [SavedServer] { servers.filter(\.on) }
    /// Each site then goes to the first server that has it.
    var several: Bool { using.count > 1 }

    func name(_ s: SavedServer) -> String {
        guard let summary = summaries[s.id] else { return "Server" }
        return summary.port == 443 ? summary.server : "\(summary.server):\(summary.port)"
    }

    func status(_ s: SavedServer) -> TunnelSnapshot.Status? { snapshot?.servers[s.id]?.status }

    /// The state of one server in a few words, while the VPN is on.
    func words(_ s: SavedServer) -> String? {
        guard s.on, [.connected, .connecting, .reconnecting].contains(phase), let status = status(s) else { return nil }
        switch status.state {
        case "connected": return "Connected"
        case "connecting": return "Connecting…"
        case "reconnecting": return status.problem.flatMap { $0.isEmpty ? nil : $0 } ?? "Reconnecting…"
        case "stopped":
            return status.error.flatMap { $0.isEmpty ? nil : $0 } ?? "Not needed now: a server above carries everything"
        default: return nil
        }
    }

    /// Its sites are not known yet, so they do not go to it.
    func unknown(_ s: SavedServer) -> Bool { s.config.catalog == nil && summaries[s.id]?.offers?.everything != true }

    /// How many of the servers that should be there are not.
    var missing: Int {
        using.filter { s in
            guard let status = status(s) else { return false }
            return status.state == "reconnecting" && status.attempt ?? 0 >= 2 || status.error?.isEmpty == false
        }.count
    }

    func move(from: IndexSet, to: Int) async {
        var new = servers
        new.move(fromOffsets: from, toOffset: to)
        await save(new)
        await arrange()
    }

    func setTakesOver(_ id: String, _ takesOver: Bool) async {
        await change(id) { $0.takesOver = takesOver }
        await arrange()
    }

    /// The last one stays on.
    func setOn(_ id: String, _ on: Bool) async {
        guard on ? using.count < Self.mostOn : using.count > 1 else { return }
        await change(id, reconnect: true) { $0.on = on }
    }

    func remove(_ id: String) async {
        var new = servers.filter { $0.id != id }
        guard !new.isEmpty else { return await removeProfile() }
        if !new.contains(where: \.on) { new[0].on = true }
        await save(new, reconnect: true)
    }

    private func arrange() async {
        guard several, [.connected, .connecting, .reconnecting].contains(phase) else { return }
        let order = using.map { TunnelMessage.Place(server: $0.id, takesOver: $0.takesOver) }
        if let fresh = await send(TunnelMessage(command: .arrange, order: order)) { snapshot = fresh }
    }

    private func change(_ id: String, reconnect: Bool = false, _ body: (inout SavedServer) -> Void) async {
        var new = servers
        guard let i = new.firstIndex(where: { $0.id == id }) else { return }
        body(&new[i])
        await save(new, reconnect: reconnect)
    }

    /// Changes the choices for the selected server.
    private func choose(reconnect: Bool = true, _ body: (inout TunnelConfiguration) -> Void) async {
        guard let s = selected else { return }
        await change(s.id, reconnect: reconnect && s.on) { body(&$0.config) }
    }

    private static func summaries(of servers: [SavedServer]) -> [String: ProfileSummary] {
        servers.reduce(into: [:]) { $0[$1.id] = try? Core.check($1.config.profile, ways: $1.config.ways).get() }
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
        let saved = SavedServer.all(in: proto?.providerConfiguration)
        summaries = Self.summaries(of: saved)
        // Nothing works with a profile the core cannot read.
        servers = saved.filter { summaries[$0.id] != nil }
        if servers.count < saved.count {
            lastError = "A saved profile cannot be read. Add a new import link."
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
        guard let manager, !servers.isEmpty else {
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
        await learn(s.servers.mapValues { ServerOffer(ways: $0.ways, catalog: $0.catalog) })
    }

    /// Asks the server what it offers without turning the VPN on. While it is on, the tunnel tells.
    func ask(again: Bool = false) async {
        guard phase == .disconnected, !asking, let s = selected else { return }
        if !again, let at = askedAt[s.id], Date().timeIntervalSince(at) < 60 { return }
        asking = true
        askError = nil
        let answer = await Core.ask(s.config)
        asking = false
        // The profile was replaced or removed meanwhile: the answer is about the old one.
        if servers.first(where: { $0.id == s.id })?.config.profile == s.config.profile {
            if case .success(let offer) = answer {
                askedAt[s.id] = Date()
                await learn([s.id: offer])
            }
            if selected?.id == s.id, case .failure(let e) = answer { askError = e.message }
        }
        if selected?.id != s.id { await ask() }
    }

    /// Keeps what the servers said they offer, for the settings and the next connections.
    private func learn(_ offers: [String: ServerOffer]) async {
        guard !importing, !restartAfterStop else { return }
        var new = servers
        for i in new.indices {
            guard let offer = offers[new[i].id] else { continue }
            var c = new[i].config
            if let ways = offer.ways, ways != c.ways, case .success = Core.check(c.profile, ways: ways) {
                // The way in use now stays the choice, also when the server has more of them.
                if c.way == nil { c.way = way(new[i]) }
                c.ways = ways
            }
            if let catalog = offer.catalog { c.catalog = catalog }
            new[i].config = c
        }
        if new != servers { await save(new) }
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

    /// Imports a profile (the client.toml text, or a roommate://import/ link) and adds it to the servers.
    /// Another profile for a server that is there replaces it, and resets the choices made for it.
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
            askError = nil
            var new = servers
            let fresh = TunnelConfiguration(profile: text)
            if let i = new.firstIndex(where: { isServer(s, $0) }) {
                askedAt[new[i].id] = nil
                new[i].config = fresh
                selectedID = new[i].id
            } else {
                new.append(SavedServer(on: using.count < Self.mostOn, config: fresh))
                selectedID = new.last?.id
            }
            await save(new, reconnect: true)
        }
    }

    /// Whether the new profile is for this server: by its address in the profile, or by one the server told about.
    private func isServer(_ new: ProfileSummary, _ s: SavedServer) -> Bool {
        let own = try? Core.check(s.config.profile).get()
        return [own, summaries[s.id]].contains { $0?.server == new.server && $0?.port == new.port }
    }

    func setRouting(_ r: TunnelConfiguration.Routing) async {
        let own = summary?.routing
        await choose { $0.routing = r.rawValue == own ? nil : r }
    }

    /// What goes through Roommate: the user's choice, or the profile's.
    var routing: TunnelConfiguration.Routing { selected.map(routing) ?? .listed }

    func routing(_ s: SavedServer) -> TunnelConfiguration.Routing {
        s.config.routing ?? summaries[s.id].flatMap { TunnelConfiguration.Routing(rawValue: $0.routing) } ?? .listed
    }

    /// How TCP connections travel: the user's choice, or the profile's; streams only when the server has them.
    var path: TunnelConfiguration.Path {
        if summary?.offers?.streams == false { return .tunnel }
        return config?.path ?? summary.flatMap { TunnelConfiguration.Path(rawValue: $0.path) } ?? .streams
    }

    func setPath(_ p: TunnelConfiguration.Path) async {
        await choose { $0.path = p }
    }

    /// Whether QUIC is a choice now: the server offers it, and the way in in use can move to it.
    var offersQuic: Bool { way == .websocket && summary?.quic == true }

    func setQuic(_ on: Bool) async {
        await choose { $0.quic = on }
    }

    func setWay(_ w: TunnelConfiguration.Way) async {
        await choose { $0.way = w }
    }

    /// The server's ways in, as far as this device knows.
    var ways: [TunnelConfiguration.Way] { selected.map(ways) ?? [] }

    private func ways(_ s: SavedServer) -> [TunnelConfiguration.Way] {
        (summaries[s.id]?.ways ?? []).compactMap(TunnelConfiguration.Way.init(rawValue:))
    }

    /// Why Roommate does not connect: with several servers, why the first one does not. A first failure is not
    /// shown: the next attempt often works.
    var problem: String? {
        guard phase == .connecting || phase == .reconnecting, let s = using.first.flatMap(status),
              let p = s.problem, !p.isEmpty, s.attempt ?? 0 >= 2 else { return nil }
        return several ? "None of your servers can be reached. \(using.first.map(name) ?? ""): \(p)" : p
    }

    /// Another way in to try, when the only server in use has one.
    var otherWay: TunnelConfiguration.Way? {
        guard !several, let s = using.first else { return nil }
        return ways(s).first { $0 != way(s) }
    }

    func useOtherWay() async {
        guard let other = otherWay, let s = using.first else { return }
        await change(s.id, reconnect: true) { $0.config.way = other }
    }

    /// The way in in use: the user's choice while the server has it.
    var way: TunnelConfiguration.Way { selected.map(way) ?? .reality }

    private func way(_ s: SavedServer) -> TunnelConfiguration.Way {
        if let chosen = s.config.way, ways(s).contains(chosen) { return chosen }
        return summaries[s.id].flatMap { TunnelConfiguration.Way(rawValue: $0.way) } ?? .reality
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
        guard let s = selected else { return }
        let changed = Set(ids), before = Set(chosenServices)
        let chosen = services.map(\.id).filter { changed.contains($0) ? on : before.contains($0) }
        guard !chosen.isEmpty else { return }
        await choose(reconnect: false) { $0.services = chosen }
        guard s.on, [.connected, .connecting, .reconnecting].contains(phase) else { return }
        if let fresh = await send(TunnelMessage(command: .select, server: s.id, services: chosen)) { snapshot = fresh }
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
        askedAt = [:]
        askError = nil
        attach(nil)
    }

    private func save(_ new: [SavedServer], reconnect: Bool = false) async {
        // At once, so that a change made while this one is being saved builds on it.
        servers = new
        summaries = Self.summaries(of: new)
        let m = manager ?? NETunnelProviderManager()
        let proto = NETunnelProviderProtocol()
        proto.providerBundleIdentifier = tunnelBundleID
        proto.serverAddress = several ? "\(using.count) servers" : using.first.flatMap { summaries[$0.id]?.server } ?? "roommate"
        proto.providerConfiguration = SavedServer.provider(new)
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
