import SwiftUI

@main
struct RoommateApp: App {
    @StateObject private var tunnel = TunnelController()
    @StateObject private var servers = ServerManager()

    var body: some Scene {
        #if os(macOS)
        Window("Roommate", id: "main") {
            ContentView()
                .environmentObject(tunnel)
                .environmentObject(servers)
        }
        .windowResizability(.contentSize)
        .defaultPosition(.topTrailing)

        // The operator's view: hidden from everyone who only imports a link.
        Window("Servers", id: "servers") {
            ServersView()
                .environmentObject(servers)
                .environmentObject(tunnel)
        }
        .defaultSize(width: 900, height: 600)

        // Closing the window keeps the app (and the menu bar item) running.
        MenuBarExtra {
            MenuBarContent()
                .environmentObject(tunnel)
                .environmentObject(servers)
        } label: {
            Image(tunnel.phase == .connected ? "MenuBarConnected" : "MenuBarDisconnected")
        }
        #else
        WindowGroup {
            ContentView()
                .environmentObject(tunnel)
                .environmentObject(servers)
        }
        #endif
    }
}

#if os(macOS)
struct MenuBarContent: View {
    @EnvironmentObject private var tunnel: TunnelController
    @EnvironmentObject private var servers: ServerManager
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        Text(tunnel.phase.words)
        switch tunnel.phase {
        case .disconnected:
            Button("Connect") { tunnel.connect() }
        case .connected, .connecting, .reconnecting:
            Button("Disconnect") { tunnel.disconnect() }
        default:
            EmptyView()
        }
        Divider()
        Button("Open Roommate") {
            openWindow(id: "main")
            NSApp.activate(ignoringOtherApps: true)
        }
        if servers.isOperator {
            Button("Your Own Servers…") {
                openWindow(id: "servers")
                NSApp.activate(ignoringOtherApps: true)
            }
        }
        Button("Quit Roommate") { NSApp.terminate(nil) }
            .keyboardShortcut("q")
    }
}
#endif

extension TunnelController.Phase {
    /// The state in one or two words.
    var words: String {
        switch self {
        case .loading: return "Starting"
        case .noProfile: return "No profile"
        case .disconnected: return "Disconnected"
        case .connecting: return "Connecting…"
        case .connected: return "Connected"
        case .reconnecting: return "Reconnecting…"
        case .disconnecting: return "Disconnecting…"
        }
    }
}
