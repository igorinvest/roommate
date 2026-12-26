import Foundation

// What the server manager answers, as it writes it (src/manager/manager.cpp and
// src/admin/json.hpp). Only read here; nothing is decided from it.

struct Bytes: Decodable, Hashable {
    var up: UInt64
    var down: UInt64
}

struct ErrorBody: Decodable, Hashable {
    var key: String
    var message: String
    var file: String
}

struct ServerStatus: Decodable {
    struct Reality: Decodable { var port: Int; var cover: String; var server_name: String }
    struct WebSocket: Decodable { var listen: String; var path: String; var domain: String; var tls: Bool }
    struct Quic: Decodable { var port: Int }
    struct User: Decodable, Identifiable {
        var name: String
        var enabled: Bool
        var connected: Int
        var month: Bytes
        var total: Bytes
        var id: String { name }
    }

    var configured: Bool
    var error: ErrorBody?
    var service: String
    var running: Bool
    var reality: Reality?
    var websocket: WebSocket?
    var quic: Quic?
    var routing: String
    var uptime_s: Int64
    var sessions: UInt64
    var month: String
    var users: [User]
    var warnings: [String]
}

/// One server, as the manager shows it.
struct ServerInfo: Decodable, Identifiable {
    var id: String
    var name: String
    var label: String
    var host: String
    var port: Int
    var user: String
    /// The key it logs in with, in words.
    var key: String
    var fingerprint: String
    /// root, sudo or needs_sudo
    var access: String
    var client_address: String
    /// checking, running, stopped, not_set_up, broken, not_installed, needs_sudo, unreachable
    var state: String
    var message: String
    var status: ServerStatus?
    var connected_now: Int
    var users: Int
    var month: Bytes
    var sudoers_line: String
    var link_address: String
    /// The Users, Settings, Services and Access pages work.
    var ready: Bool

    var stateWords: String {
        switch state {
        case "checking": return "Checking…"
        case "running": return "Running"
        case "stopped": return "Stopped"
        case "not_set_up": return "Not set up"
        case "broken": return "Configuration error"
        case "not_installed": return "Roommate not installed"
        case "needs_sudo": return "Needs sudo"
        case "unreachable": return "Unreachable"
        default: return state
        }
    }
}

struct ServerList: Decodable { var servers: [ServerInfo] }

struct PendingServer: Decodable { var pending: String; var fingerprint: String }

struct KeyLine: Decodable { var line: String; var fingerprint: String }

struct NameCheck: Decodable { var ok: Bool; var rule: String; var suggestion: String }

struct SuggestedName: Decodable { var name: String }

struct Applied: Decodable {
    var state: String
    var text: String
}

struct UserChange: Decodable {
    var change: String
    /// Set when the change was saved but the running server did not take it yet.
    var warning: String
}

struct UserProfile: Decodable { var name: String; var link: String }

struct AddResults: Decodable {
    struct One: Decodable {
        var server: String
        var server_name: String
        var ok: Bool
        var link: String
        var error: String
        var warning: String
    }
    var results: [One]
}

struct Connected: Decodable { var user: String; var link: String; var added: Bool }

struct SelfTest: Decodable {
    struct Check: Decodable { var result: String; var text: String }
    var passed: Bool
    var checks: [Check]
}

struct SettingRow: Decodable, Identifiable {
    var key: String
    /// text, integer, boolean, texts or integers
    var kind: String
    var help: String
    var `default`: String
    var set: Bool
    /// The value as typed (lists comma-separated); empty when not set.
    var text: String
    /// How to show it.
    var label: String
    /// website, traffic or advanced; empty: only in the configuration file
    var pane: String
    var explain: String
    var choices: [String]
    var unit: String
    /// Changing it breaks users' links.
    var links: Bool
    var id: String { key }
}

struct SettingRows: Decodable {
    var settings: [SettingRow]
    /// The certificate WebSocket and QUIC use, or why there is none; nil while WebSocket is off.
    var certificate: ServerCertificate?
    /// What visitors see; nil while the configuration has an error.
    var website: ServerWebsite?
}

struct ServerWebsite: Decodable, Equatable {
    /// own, other or none
    var kind: String
    var name: String
    var reality: Bool
    var websocket: Bool
    var quic: Bool
    /// What does not work or fit, or empty.
    var problem: String
    /// For "own": the site's local port when REALITY is in front of it, else 0.
    var port: Int
    /// The TCP port devices connect to, and what could be better.
    var listen: Int
    var advice: String
    /// What the web server needs for the hidden path, when one is in front of WebSocket.
    var nginx: String
    var caddy: String
    /// WebSocket's own port, when it takes clients itself; else 0.
    var websocket_port: Int
    /// A free port for one more way in; 0 when none of the usual ones is.
    var free_port: Int
}

struct ServerCertificate: Decodable {
    /// nginx, Caddy, Let's Encrypt, Roommate or file
    var source: String
    var file: String
    var names: [String]
    /// When it expires, Unix time.
    var until: Int
    /// A public authority vouches for it; otherwise users' links carry its fingerprint.
    var trusted: Bool
    /// Set when there is no usable certificate.
    var problem: String
}

struct SettingChanged: Decodable {
    var set: Bool
    /// The new value, as in SettingRow.
    var text: String
    var restart_needed: Bool
    var can_restart: Bool
    var restart_command: String
    /// The change goes into client configurations: these users need a new import link.
    var new_links: Bool
    var users: [String]
}

struct Catalog: Decodable {
    struct Service: Decodable, Identifiable {
        var id: String
        var name: String
        var domains: [String]
        var prefixes: Int
        var downloads: Bool
        var ranges: Int
        var updated: Int64
        /// Network numbers and fixed ranges, as typed when adding.
        var addresses: [String]
        /// The community list its sites come from, or empty.
        var list: String
    }
    var services: [Service]
}

struct ServiceAdded: Decodable {
    var service: Catalog.Service
    /// Set when it was saved but the running server did not take it yet.
    var warning: String
}

struct ServiceRemoved: Decodable {
    /// As in ServiceAdded.
    var warning: String
}

struct CatalogRefresh: Decodable {
    struct One: Decodable { var id: String; var result: String; var ranges: Int }
    var services: [One]
    var applied: Applied
}

struct Access: Decodable {
    struct Key: Decodable, Identifiable {
        var fingerprint: String
        var device: String
        var limited: Bool
        var this_device: Bool
        var id: String { fingerprint }
    }
    /// The login's key runs only roommated, so the keys cannot be read.
    var limited: Bool
    var keys: [Key]
    var others: Int
}
