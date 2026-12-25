import Combine
import CryptoKit
import Foundation
import RoommateManager
import Security
import SwiftUI
#if os(macOS)
import AppKit
#else
import UIKit
#endif

// The app's side of the server manager (src/manager, C++): it sends requests as JSON and shows what
// comes back. Every decision about servers is made there; here are only the things the platform
// owns: the device key (Secure Enclave), the Keychain, and the screens.

/// An error the manager answered with.
struct ManagerFailure: LocalizedError, Decodable {
    var kind: String
    var key: String
    var message: String
    var errorDescription: String? { message }
}

/// The operator's servers, as the manager shows them.
@MainActor
final class ServerManager: ObservableObject {
    @Published private(set) var servers: [ServerInfo] = []
    @Published var lastError: String?

    private var handle: OpaquePointer?
    private let host: ManagerHost
    private var waiting: [UInt64: CheckedContinuation<Data, Error>] = [:]
    private var nextID: UInt64 = 1

    /// The Servers section shows only once a server was added.
    var isOperator: Bool { !servers.isEmpty }

    init() {
        let dir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Roommate", isDirectory: true)
        try? FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        host = ManagerHost()
        let context = Unmanaged.passRetained(host).toOpaque()
        let callbacks = rm_manager_host(
            context: context,
            event: { ctx, json in
                guard let ctx, let json else { return }
                Unmanaged<ManagerHost>.fromOpaque(ctx).takeUnretainedValue().event(String(cString: json))
            },
            device_key_public: { ctx, out in
                guard let ctx, let out else { return 1 }
                guard let point = Unmanaged<ManagerHost>.fromOpaque(ctx).takeUnretainedValue().devicePublicPoint(),
                      point.count == 65 else { return 1 }
                point.copyBytes(to: out, count: 65)
                return 0
            },
            device_key_sign: { ctx, data, len, der, derLen in
                guard let ctx, let data, let der, let derLen else { return 1 }
                let signed = Unmanaged<ManagerHost>.fromOpaque(ctx).takeUnretainedValue()
                    .deviceSign(Data(bytes: data, count: len))
                guard let signed, signed.count <= derLen.pointee else { return 1 }
                signed.copyBytes(to: der, count: signed.count)
                derLen.pointee = signed.count
                return 0
            },
            secret_put: { ctx, name, data, len in
                guard let ctx, let name else { return 1 }
                let bytes = data.map { Data(bytes: $0, count: len) } ?? Data()
                return Unmanaged<ManagerHost>.fromOpaque(ctx).takeUnretainedValue().secrets
                    .save(bytes, account: String(cString: name)) ? 0 : 1
            },
            secret_get: { ctx, name, data, len in
                guard let ctx, let name, let len else { return 1 }
                guard let found = Unmanaged<ManagerHost>.fromOpaque(ctx).takeUnretainedValue().secrets
                    .load(String(cString: name)) else { return 1 }
                if let data {
                    guard found.count <= len.pointee else { return 1 }
                    found.copyBytes(to: data, count: found.count)
                }
                len.pointee = found.count
                return 0
            },
            secret_delete: { ctx, name in
                guard let ctx, let name else { return }
                Unmanaged<ManagerHost>.fromOpaque(ctx).takeUnretainedValue().secrets.delete(String(cString: name))
            }
        )
        var error: UnsafeMutablePointer<CChar>?
        handle = rm_manager_create(dir.path, Self.deviceName, callbacks, &error)
        if handle == nil {
            lastError = error.map { String(cString: $0) } ?? "The server manager could not start."
            rm_manager_string_free(error)
        }
        host.receive = { [weak self] json in
            guard let self else { return }
            // The main queue keeps the manager's order: a server list before the answer after it.
            DispatchQueue.main.async { MainActor.assumeIsolated { self.receive(json) } }
        }
        if let list: ServerList = try? query(["do": "servers.list"]) {
            servers = list.servers
        }
    }

    func server(_ id: String) -> ServerInfo? { servers.first { $0.id == id } }

    // MARK: Requests

    /// A request answered at once (no network).
    func query<T: Decodable>(_ request: [String: Any], as: T.Type = T.self) throws -> T {
        guard let handle, let text = Self.json(request), let out = rm_manager_query(handle, text) else {
            throw ManagerFailure(kind: "request", key: "", message: "The server manager is not running.")
        }
        defer { rm_manager_string_free(out) }
        let data = Data(String(cString: out).utf8)
        if let failed = try? JSONDecoder().decode(ErrorReply.self, from: data) { throw failed.error }
        return try JSONDecoder().decode(T.self, from: data)
    }

    /// A request run in the background; its result, or the manager's error.
    func send<T: Decodable>(_ request: [String: Any], as: T.Type = T.self) async throws -> T {
        let data = try await sendRaw(request)
        do {
            return try JSONDecoder().decode(T.self, from: data)
        } catch {
            throw ManagerFailure(kind: "unreadable", key: "", message: "The app could not read the manager's answer.")
        }
    }

    /// For requests whose result is only "done".
    func run(_ request: [String: Any]) async throws {
        _ = try await sendRaw(request)
    }

    /// Like `run`, but a failure goes to `lastError`.
    func perform(_ request: [String: Any]) async {
        do { try await run(request) } catch { lastError = error.localizedDescription }
    }

    private func sendRaw(_ request: [String: Any]) async throws -> Data {
        guard let handle else {
            throw ManagerFailure(kind: "request", key: "", message: "The server manager is not running.")
        }
        let id = nextID
        nextID += 1
        var r = request
        r["id"] = id
        guard let text = Self.json(r) else {
            throw ManagerFailure(kind: "request", key: "", message: "The request could not be written.")
        }
        return try await withCheckedThrowingContinuation { c in
            waiting[id] = c
            rm_manager_send(handle, text)
        }
    }

    // MARK: Events

    private func receive(_ json: String) {
        guard let data = json.data(using: .utf8),
              let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return }
        if let id = (object["id"] as? NSNumber)?.uint64Value, let c = waiting.removeValue(forKey: id) {
            if let e = object["error"], let d = try? JSONSerialization.data(withJSONObject: e),
               let failure = try? JSONDecoder().decode(ManagerFailure.self, from: d) {
                c.resume(throwing: failure)
            } else if let result = object["result"], let d = try? JSONSerialization.data(withJSONObject: result) {
                c.resume(returning: d)
            } else {
                c.resume(throwing: ManagerFailure(kind: "unreadable", key: "", message: "The manager answered nothing."))
            }
            return
        }
        switch object["event"] as? String {
        case "servers":
            if let list = try? JSONDecoder().decode(ServerList.self, from: data) { servers = list.servers }
        default:
            break
        }
    }

    private static func json(_ object: [String: Any]) -> String? {
        guard let d = try? JSONSerialization.data(withJSONObject: object) else { return nil }
        return String(data: d, encoding: .utf8)
    }

    private struct ErrorReply: Decodable { var error: ManagerFailure }

    // MARK: This device

    static var deviceName: String {
        #if os(macOS)
        return Host.current().localizedName ?? "Mac"
        #else
        return UIDevice.current.name
        #endif
    }
}

// MARK: - What the platform gives the manager

/// Called from the manager's threads: everything here is safe to use from any thread.
nonisolated final class ManagerHost: @unchecked Sendable {
    let secrets = Keychain(service: "roommate.server-key-file")
    private let deviceKey = DeviceKey()
    private let lock = NSLock()
    private var receiver: (@Sendable (String) -> Void)?

    var receive: (@Sendable (String) -> Void)? {
        get { lock.withLock { receiver } }
        set { lock.withLock { receiver = newValue } }
    }

    func event(_ json: String) { receive?(json) }

    func devicePublicPoint() -> Data? { try? deviceKey.publicPoint() }

    func deviceSign(_ data: Data) -> Data? { try? deviceKey.sign(data) }
}

/// The key this device logs in to servers with: P-256, in the Secure Enclave where there is one
/// (it cannot be copied off the device), else a software key kept in the Keychain on this device
/// only. Made on first use.
nonisolated final class DeviceKey: @unchecked Sendable {
    private enum Key {
        case enclave(SecureEnclave.P256.Signing.PrivateKey)
        case software(P256.Signing.PrivateKey)

        var publicKey: P256.Signing.PublicKey {
            switch self {
            case .enclave(let k): return k.publicKey
            case .software(let k): return k.publicKey
            }
        }
    }

    private let keychain = Keychain(service: "roommate.device-key")
    private let lock = NSLock()
    private var cached: Key?

    func publicPoint() throws -> Data { try key().publicKey.x963Representation }

    func sign(_ data: Data) throws -> Data {
        switch try key() {
        case .enclave(let k): return try k.signature(for: data).derRepresentation
        case .software(let k): return try k.signature(for: data).derRepresentation
        }
    }

    private func key() throws -> Key {
        try lock.withLock {
            if let cached { return cached }
            let k = try loadOrMake()
            cached = k
            return k
        }
    }

    // Stored as one byte ("e" enclave, "s" software) and the key's data.
    private func loadOrMake() throws -> Key {
        if let stored = keychain.load("device"), let kind = stored.first {
            let rest = stored.dropFirst()
            if kind == UInt8(ascii: "e"), let k = try? SecureEnclave.P256.Signing.PrivateKey(dataRepresentation: rest) {
                return .enclave(k)
            }
            if kind == UInt8(ascii: "s"), let k = try? P256.Signing.PrivateKey(rawRepresentation: rest) {
                return .software(k)
            }
        }
        let made: Key
        var data: Data
        if SecureEnclave.isAvailable, let k = try? SecureEnclave.P256.Signing.PrivateKey() {
            made = .enclave(k)
            data = Data("e".utf8) + k.dataRepresentation
        } else {
            let k = P256.Signing.PrivateKey()
            made = .software(k)
            data = Data("s".utf8) + k.rawRepresentation
        }
        guard keychain.save(data, account: "device") else {
            throw ManagerFailure(kind: "keychain", key: "", message: "The Keychain did not keep this device's key.")
        }
        return made
    }
}

/// Generic passwords in the Keychain, on this device only (never synced).
nonisolated struct Keychain: Sendable {
    let service: String

    func load(_ account: String) -> Data? {
        var q = base(account)
        q[kSecReturnData as String] = true
        q[kSecMatchLimit as String] = kSecMatchLimitOne
        var out: CFTypeRef?
        var status = SecItemCopyMatching(q as CFDictionary, &out)
        if status == errSecMissingEntitlement {
            status = SecItemCopyMatching(Self.legacy(q) as CFDictionary, &out)
        }
        return status == errSecSuccess ? out as? Data : nil
    }

    func save(_ data: Data, account: String) -> Bool {
        delete(account)
        var item = base(account)
        item[kSecValueData as String] = data
        item[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        var status = SecItemAdd(item as CFDictionary, nil)
        if status == errSecMissingEntitlement {
            // An unsigned build has no keychain group, so the data protection keychain is closed to
            // it; the login keychain is local to this Mac too.
            var legacy = Self.legacy(item)
            legacy.removeValue(forKey: kSecAttrAccessible as String)
            status = SecItemAdd(legacy as CFDictionary, nil)
        }
        return status == errSecSuccess
    }

    func delete(_ account: String) {
        if SecItemDelete(base(account) as CFDictionary) == errSecMissingEntitlement {
            SecItemDelete(Self.legacy(base(account)) as CFDictionary)
        }
    }

    private func base(_ account: String) -> [String: Any] {
        var q: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: account,
            kSecAttrSynchronizable as String: false,
        ]
        #if os(macOS)
        q[kSecUseDataProtectionKeychain as String] = true
        #endif
        return q
    }

    private static func legacy(_ q: [String: Any]) -> [String: Any] {
        var q = q
        q.removeValue(forKey: kSecUseDataProtectionKeychain as String)
        return q
    }
}

// MARK: - Small things for the screens

func byteWords(_ n: UInt64) -> String {
    ByteCountFormatter.string(fromByteCount: Int64(clamping: n), countStyle: .binary)
}

#if os(macOS)
func copyToClipboard(_ s: String) {
    NSPasteboard.general.clearContents()
    NSPasteboard.general.setString(s, forType: .string)
}
#else
func copyToClipboard(_ s: String) { UIPasteboard.general.string = s }
#endif
