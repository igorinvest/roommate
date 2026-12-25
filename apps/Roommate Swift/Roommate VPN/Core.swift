import Foundation
import RoommateCore

/// What the app shows about a profile, read by the same parser the tunnel uses.
struct ProfileSummary: Decodable, Equatable {
    /// Server and port of the way in in use.
    var server: String
    var port: Int
    /// "reality" or "websocket": the one used when the user chose none.
    var way: String
    /// Every way in known: the server's, or the profile's one before the first connection.
    var ways: [String]
    var routing: String
    /// "streams" or "tunnel"
    var path: String
    /// The server offers QUIC to WebSocket devices.
    var quic: Bool
    var services: [String]
    /// What else the server said it offers; nil before it did.
    var offers: Offers?

    struct Offers: Decodable, Equatable {
        var streams: Bool
        /// All traffic; otherwise only the services in its list.
        var everything: Bool
    }
}

nonisolated struct CoreError: LocalizedError {
    var message: String
    var errorDescription: String? { message }
}

/// What a server says it offers.
nonisolated struct ServerOffer: Sendable {
    var ways: String?
    var catalog: ServiceCatalog?
}

/// The C++ core's functions for the app. The tunnel itself runs in the extension.
enum Core {
    static func check(_ profile: String, ways: String? = nil) -> Result<ProfileSummary, CoreError> {
        var summary: UnsafeMutablePointer<CChar>?
        if let error = take(rm_profile_check(profile, ways, &summary)) {
            return .failure(CoreError(message: error))
        }
        guard let json = take(summary),
              let parsed = try? JSONDecoder().decode(ProfileSummary.self, from: Data(json.utf8)) else {
            return .failure(CoreError(message: "The profile could not be read."))
        }
        return .success(parsed)
    }

    /// Profile text from a roommate://import/ link.
    static func profile(fromLink link: String) -> Result<String, CoreError> {
        var error: UnsafeMutablePointer<CChar>?
        if let text = take(rm_import_link_parse(link.trimmingCharacters(in: .whitespacesAndNewlines), &error)) {
            return .success(text)
        }
        return .failure(CoreError(message: take(error) ?? "Not a Roommate import link."))
    }

    /// Signs in to the server, reads what it offers and leaves. The VPN stays off and this device's
    /// network is not touched.
    static func ask(_ config: TunnelConfiguration) async -> Result<ServerOffer, CoreError> {
        await withCheckedContinuation { done in
            let thread = Thread { done.resume(returning: askNow(config)) }
            thread.name = "roommate.ask"
            thread.stackSize = 1 << 20
            thread.start()
        }
    }

    private nonisolated final class Heard {
        var offer = ServerOffer()
        var problem: String?
    }

    private nonisolated static func askNow(_ config: TunnelConfiguration) -> Result<ServerOffer, CoreError> {
        // A connection the server drops must not end the app.
        signal(SIGPIPE, SIG_IGN)
        let heard = Heard()
        var cb = rm_callbacks()
        cb.context = Unmanaged.passUnretained(heard).toOpaque()
        cb.ways = { ctx, text in
            guard let ctx, let text else { return }
            Unmanaged<Heard>.fromOpaque(ctx).takeUnretainedValue().offer.ways = String(cString: text)
        }
        cb.status = { ctx, json in
            guard let ctx, let json,
                  let s = try? JSONDecoder().decode(TunnelSnapshot.Status.self, from: Data(String(cString: json).utf8)),
                  let problem = s.problem, !problem.isEmpty else { return }
            Unmanaged<Heard>.fromOpaque(ctx).takeUnretainedValue().problem = problem
        }
        cb.catalog = { ctx, json in
            guard let ctx, let json else { return }
            Unmanaged<Heard>.fromOpaque(ctx).takeUnretainedValue().offer.catalog =
                try? JSONDecoder().decode(ServiceCatalog.self, from: Data(String(cString: json).utf8))
        }
        return withExtendedLifetime(heard) {
            var error: UnsafeMutablePointer<CChar>?
            let created = config.withOptions(askSeconds: 15) { rm_tunnel_create(config.profile, $0, cb, &error) }
            guard let created else {
                return .failure(CoreError(message: take(error) ?? "The profile is not valid."))
            }
            defer { rm_tunnel_free(created) }
            let code = rm_tunnel_run(created)
            if code == 0 { return .success(heard.offer) }
            return .failure(CoreError(message: rm_error_is_login(code) != 0
                ? String(cString: rm_error_text(code))
                : heard.problem ?? "The server did not answer."))
        }
    }

    private nonisolated static func take(_ s: UnsafeMutablePointer<CChar>?) -> String? {
        guard let s else { return nil }
        defer { rm_string_free(s) }
        return String(cString: s)
    }
}
