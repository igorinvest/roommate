import SwiftUI

/// The main window: one switch and the state, everything else one click away.
struct ContentView: View {
    @EnvironmentObject private var tunnel: TunnelController
    @EnvironmentObject private var servers: ServerManager
    @State private var more: More?

    /// The settings, open at a page.
    private struct More: Identifiable {
        var page: MoreView.Page?
        var id: String { page?.rawValue ?? "" }
    }

    var body: some View {
        VStack(spacing: 0) {
            header
            Spacer()
            if tunnel.phase == .noProfile {
                ImportView()
            } else {
                VStack(spacing: 18) {
                    LogoMark(connected: tunnel.phase == .connected, size: 72)
                        .padding(.bottom, 6)
                    ConnectSwitch(phase: tunnel.phase) { tunnel.toggle() }
                    Text(tunnel.phase.words)
                        .font(.system(size: 22, weight: .semibold, design: .rounded))
                    Text(detail)
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .multilineTextAlignment(.center)
                        .frame(height: 36, alignment: .top)
                        // The column is as wide as the window, not as its words: otherwise new words
                        // move the logo and the switch, and their animations show it.
                        .frame(maxWidth: .infinity)
                }
            }
            Spacer()
            if let problem = tunnel.problem {
                ConnectionProblem(text: problem) {
                    if let other = tunnel.otherWay {
                        Button("Use \(other.name)") { Task { await tunnel.useOtherWay() } }
                    }
                    Button("Details") { more = More(page: .diagnostics) }
                }
                .padding([.horizontal, .bottom], 14)
            } else if let ended = tunnel.ended {
                ConnectionProblem(text: ended.text) {
                    if ended.login {
                        Button("Replace Profile") { more = More(page: .servers) }
                    } else {
                        Button("Details") { more = More(page: .diagnostics) }
                    }
                    Button("Dismiss") { tunnel.ended = nil }
                }
                .padding([.horizontal, .bottom], 14)
            }
            if let error = tunnel.lastError {
                ErrorBanner(text: error) { tunnel.lastError = nil }
                    .padding([.horizontal, .bottom], 14)
            }
        }
        #if os(macOS)
        .frame(width: 320, height: 420)
        #else
        .frame(maxWidth: 420)
        #endif
        .sheet(item: $more) { m in
            MoreView(page: m.page).environmentObject(tunnel).environmentObject(servers)
        }
    }

    private var header: some View {
        HStack {
            Text("Roommate")
                .font(.system(size: Self.titleSize, weight: .bold, design: .rounded))
            Spacer()
            if tunnel.phase != .noProfile && tunnel.phase != .loading {
                Button {
                    more = More()
                } label: {
                    Image(systemName: "gearshape")
                        .font(.system(size: Self.titleSize))
                }
                .buttonStyle(.borderless)
                .help("Services, profile and diagnostics")
                .keyboardShortcut(",", modifiers: .command)
            }
        }
        .padding(.horizontal, 16)
        .padding(.top, 12)
    }

    #if os(macOS)
    private static let titleSize: CGFloat = 15
    #else
    private static let titleSize: CGFloat = 20
    #endif

    private var detail: String {
        switch tunnel.phase {
        case .connected where tunnel.several:
            let all = tunnel.using.count, missing = tunnel.missing
            return missing == 0 ? "Each site goes to the first of your \(all) servers that has it."
                                : "\(missing) of your \(all) servers cannot be reached now. See Settings > Servers."
        case .connected:
            return tunnel.using.first.map(tunnel.routing) == .full ? "All your traffic goes through Roommate." : "Your chosen services go through Roommate."
        case .disconnected:
            return tunnel.several ? "Ready for \(tunnel.using.count) servers"
                                  : tunnel.using.first.map { "Ready for \(tunnel.name($0))" } ?? ""
        default:
            return ""
        }
    }
}

/// Why Roommate does not connect or turned off, with buttons for what the user can do about it.
struct ConnectionProblem<Actions: View>: View {
    var text: String
    @ViewBuilder var actions: Actions

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            ProblemText(text)
            HStack { actions }
            .buttonStyle(.bordered)
            .controlSize(.small)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(10)
        .background(RoundedRectangle(cornerRadius: Theme.corner).fill(.quaternary))
    }
}

struct ErrorBanner: View {
    var text: String
    var dismiss: () -> Void

    var body: some View {
        HStack(alignment: .top, spacing: 8) {
            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Theme.busy)
            Text(text).font(.callout).fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
            Button(action: dismiss) { Image(systemName: "xmark") }
                .buttonStyle(.borderless)
                .accessibilityLabel("Dismiss")
        }
        .padding(10)
        .background(RoundedRectangle(cornerRadius: Theme.corner).fill(.quaternary))
    }
}

#Preview {
    ContentView().environmentObject(TunnelController()).environmentObject(ServerManager())
}
