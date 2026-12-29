import Foundation
import RoommateCore

/// What the app saves in the VPN configuration (NETunnelProviderProtocol.providerConfiguration)
/// and the tunnel extension reads when the system starts it: the user's servers, in the order that decides
/// which one gets a site that several of them have. Shared by both targets.
nonisolated struct SavedServer: Equatable, Identifiable, Sendable {
    /// What the core calls it, too.
    var id = UUID().uuidString
    var on = true
    /// May carry the sites of a server that is down, when it has them too.
    var takesOver = true
    var config: TunnelConfiguration

    static func all(in provider: [String: Any]?) -> [SavedServer] {
        (provider?["servers"] as? [[String: Any]] ?? []).compactMap { entry in
            guard let id = entry["id"] as? String, let config = TunnelConfiguration(provider: entry) else { return nil }
            return SavedServer(id: id, on: entry["on"] as? Bool ?? true, takesOver: entry["takes_over"] as? Bool ?? true,
                               config: config)
        }
    }

    static func provider(_ servers: [SavedServer]) -> [String: Any] {
        ["servers": servers.map { s in
            s.config.provider.merging(["id": s.id, "on": s.on, "takes_over": s.takesOver]) { $1 }
        }]
    }
}

/// One server: the profile (who the user is), what the server said it offers, and the user's choices.
nonisolated struct TunnelConfiguration: Equatable, Sendable {
    enum Routing: String, Sendable { case listed, full }
    /// How TCP connections travel: each as its own stream, or as packets in the tunnel.
    enum Path: String, Sendable { case streams, tunnel }
    /// A way in: how the device reaches the server. The server says which ones it has.
    enum Way: String, Sendable, CaseIterable { case reality, websocket }

    /// The profile (client.toml) as imported.
    var profile: String
    /// nil keeps the profile's choice.
    var routing: Routing?
    /// nil keeps the profile's choice.
    var path: Path?
    /// Move to QUIC when the server offers it. Off for networks that carry UDP badly.
    var quic = true
    /// The user's choice; nil keeps the way in the first connection used.
    var way: Way?
    /// The server's ways in as it last told (the core's text); nil before it did: the profile's own way is
    /// used then.
    var ways: String?
    /// The chosen services; nil keeps the profile's list.
    var services: [String]?
    /// The services the server offers, as it last told; nil before it did.
    var catalog: ServiceCatalog?

    init(profile: String, routing: Routing? = nil, way: Way? = nil, ways: String? = nil,
         services: [String]? = nil) {
        self.profile = profile
        self.routing = routing
        self.way = way
        self.ways = ways
        self.services = services
    }

    init?(provider: [String: Any]?) {
        guard let provider, let profile = provider["profile"] as? String else { return nil }
        self.profile = profile
        routing = (provider["routing"] as? String).flatMap(Routing.init(rawValue:))
        path = (provider["path"] as? String).flatMap(Path.init(rawValue:))
        quic = provider["quic"] as? Bool ?? true
        way = (provider["way"] as? String).flatMap(Way.init(rawValue:))
        ways = provider["ways"] as? String
        services = provider["services"] as? [String]
        catalog = (provider["catalog"] as? Data).flatMap { try? JSONDecoder().decode(ServiceCatalog.self, from: $0) }
    }

    var provider: [String: Any] {
        var out: [String: Any] = ["profile": profile]
        if let routing { out["routing"] = routing.rawValue }
        if let path { out["path"] = path.rawValue }
        if !quic { out["quic"] = false }
        if let way { out["way"] = way.rawValue }
        if let ways { out["ways"] = ways }
        if let services { out["services"] = services }
        if let catalog, let data = try? JSONEncoder().encode(catalog) { out["catalog"] = data }
        return out
    }
}

/// The services a server offers.
nonisolated struct ServiceCatalog: Codable, Equatable, Sendable {
    struct Service: Codable, Equatable, Identifiable, Sendable {
        var id: String
        var name: String
        /// On by the server's default. The user's choice is TunnelConfiguration.services.
        var selected: Bool
    }
    var version: String
    var services: [Service]
}

/// A request from the app to the running tunnel (NETunnelProviderSession.sendProviderMessage).
/// The answer is a TunnelSnapshot as JSON.
nonisolated struct TunnelMessage: Codable, Sendable {
    /// `select`: the services of a server. `arrange`: a new order of the servers that are on.
    enum Command: String, Codable, Sendable { case status, select, arrange }
    var command: Command
    var server: String?
    var services: [String]?
    var order: [Place]?

    struct Place: Codable, Sendable {
        var server: String
        var takesOver: Bool
    }
}

/// Why the tunnel ended by itself, as the error the system keeps for the app. An NSError with its words
/// inside: a Swift error's words do not survive the way from the extension to the app.
nonisolated enum TunnelEnd {
    static let domain = "roommate.tunnel"

    static func error(_ code: Int32) -> NSError {
        NSError(domain: domain, code: Int(code),
                userInfo: [NSLocalizedDescriptionKey: String(cString: rm_error_text(code))])
    }

    /// The server did not accept the profile.
    static func isLogin(_ e: NSError) -> Bool {
        e.domain == domain && rm_error_is_login(Int32(truncatingIfNeeded: e.code)) != 0
    }
}

/// The tunnel's answer: its last status, what it knows about each server that is on, and recent log lines.
nonisolated struct TunnelSnapshot: Decodable, Sendable {
    struct Status: Decodable, Sendable {
        var state: String?
        var address: String?
        var transport: String?
        var error: String?
        /// Why the last attempt failed, and how many failed in a row.
        var problem: String?
        var attempt: Int?
    }
    struct Server: Decodable, Sendable {
        var status: Status?
        var catalog: ServiceCatalog?
        var ways: String?
    }
    var status: Status
    var servers: [String: Server]
    var log: [String]
}

// MARK: - For the C++ core

nonisolated extension TunnelConfiguration {
    /// Calls body with the C options for this configuration, valid during the call. With askSeconds the
    /// server is only asked what it offers.
    func withOptions<R>(askSeconds: UInt32 = 0, _ body: (UnsafePointer<rm_options>) -> R) -> R {
        withCStrings(services ?? []) { ptrs in
            var o = rm_options()
            o.routing = switch routing {
            case .full: RM_ROUTING_FULL
            case .listed: RM_ROUTING_LISTED
            case nil: RM_ROUTING_PROFILE
            }
            o.ask_seconds = askSeconds
            o.path = switch path {
            case .streams: RM_PATH_STREAMS
            case .tunnel: RM_PATH_TUNNEL
            case nil: RM_PATH_PROFILE
            }
            o.no_quic = quic ? 0 : 1
            o.has_services = services == nil ? 0 : 1
            o.services = ptrs
            o.service_count = services?.count ?? 0
            // An empty string is no way in: the core then keeps the profile's.
            return (way?.rawValue ?? "").withCString { w in
                (ways ?? "").withCString { known in
                    o.way = w
                    o.ways = known
                    return withUnsafePointer(to: &o) { body($0) }
                }
            }
        }
    }
}

/// Calls body with the servers as the core takes them, valid during the call.
nonisolated func withCServers<R>(_ servers: [SavedServer], _ body: (UnsafePointer<rm_server>?, Int) -> R) -> R {
    func add(_ rest: ArraySlice<SavedServer>, _ done: [rm_server]) -> R {
        guard let s = rest.first else { return done.withUnsafeBufferPointer { body($0.baseAddress, $0.count) } }
        return s.id.withCString { id in
            s.config.profile.withCString { profile in
                s.config.withOptions { options in
                    add(rest.dropFirst(), done + [rm_server(id: id, profile: profile, options: options.pointee,
                                                            on: s.on ? 1 : 0, takes_over: s.takesOver ? 1 : 0)])
                }
            }
        }
    }
    return add(servers[...], [])
}

nonisolated func withCStrings<R>(_ strings: [String], _ body: (UnsafePointer<UnsafePointer<CChar>?>?) -> R) -> R {
    let dups = strings.map { strdup($0) }
    defer { dups.forEach { free($0) } }
    let ptrs = dups.map { UnsafePointer<CChar>($0) }
    return ptrs.withUnsafeBufferPointer { body($0.baseAddress) }
}
