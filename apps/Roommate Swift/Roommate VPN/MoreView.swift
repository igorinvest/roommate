import SwiftUI
#if os(macOS)
import AppKit
#else
import UIKit
#endif

/// Everything besides the switch: servers, connection, traffic, diagnostics.
struct MoreView: View {
    enum Page: String { case servers, connection, traffic, diagnostics }

    /// The page to open at.
    init(page: Page? = nil) {
        #if os(macOS)
        _page = State(initialValue: page ?? .connection)
        #else
        _path = State(initialValue: page.map { [$0] } ?? [])
        #endif
    }

    @EnvironmentObject private var tunnel: TunnelController
    @EnvironmentObject private var servers: ServerManager
    @Environment(\.dismiss) private var dismiss
    #if os(macOS)
    @Environment(\.openWindow) private var openWindow
    @State private var page: Page
    #else
    @State private var showingServers = false
    @State private var path: [Page]
    #endif

    var body: some View {
        #if os(macOS)
        VStack(spacing: 0) {
            TabView(selection: $page) {
                ConnectionView().tabItem { Text("Connection") }.tag(Page.connection)
                TrafficView().tabItem { Text("Traffic") }.tag(Page.traffic)
                SavedServersView().tabItem { Text("Servers") }.tag(Page.servers)
                DiagnosticsView().tabItem { Text("Diagnostics") }.tag(Page.diagnostics)
            }
            .padding([.horizontal, .top], 12)
            HStack {
                Button("Manage Your Own Server…") {
                    dismiss()
                    openWindow(id: "servers")
                }
                .help("Run Roommate servers from this app over SSH")
                Spacer()
                Button("Done") { dismiss() }.keyboardShortcut(.defaultAction)
            }
            .padding(12)
        }
        .frame(width: 460, height: 560)
        #else
        NavigationStack(path: $path) {
            List {
                NavigationLink(value: Page.connection) {
                    Label("Connection", systemImage: "door.left.hand.open")
                }
                NavigationLink(value: Page.traffic) {
                    Label("Traffic", systemImage: "arrow.left.arrow.right")
                }
                NavigationLink(value: Page.servers) {
                    Label("Servers", systemImage: "list.number")
                }
                NavigationLink(value: Page.diagnostics) {
                    Label("Diagnostics", systemImage: "stethoscope")
                }
                Section {
                    Button { showingServers = true } label: {
                        Label("Manage Your Own Server", systemImage: "server.rack")
                    }
                }
            }
            .fullScreenCover(isPresented: $showingServers) {
                NavigationStack {
                    ServersView()
                        .toolbar {
                            ToolbarItem(placement: .cancellationAction) { Button("Close") { showingServers = false } }
                        }
                }
                .environmentObject(servers)
                .environmentObject(tunnel)
            }
            .navigationDestination(for: Page.self) { p in
                switch p {
                case .connection: ConnectionView().navigationTitle("Connection")
                case .traffic: TrafficView().navigationTitle("Traffic")
                case .servers: SavedServersView().navigationTitle("Servers")
                case .diagnostics: DiagnosticsView().navigationTitle("Diagnostics").padding()
                }
            }
            .navigationTitle("Roommate")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) { Button("Done") { dismiss() } }
            }
        }
        #endif
    }
}

extension View {
    /// onChange without the iOS 17 deprecation, while the Mac app still supports macOS 13.
    @ViewBuilder func whenChanged<V: Equatable>(_ value: V, _ action: @escaping () -> Void) -> some View {
        #if os(macOS)
        onChange(of: value) { _ in action() }
        #else
        onChange(of: value) { action() }
        #endif
    }

    /// Radio buttons on the Mac, an inline list on iOS.
    @ViewBuilder func choiceStyle() -> some View {
        #if os(macOS)
        pickerStyle(.radioGroup)
        #else
        pickerStyle(.inline)
        #endif
    }
}

/// How this device reaches the server. Every kind is listed; one the server does not have says so when
/// picked, and the choice stays as it was.
struct ConnectionView: View {
    @EnvironmentObject private var tunnel: TunnelController

    private enum Refused: Equatable { case way(TunnelConfiguration.Way), quic, streams }
    @State private var refused: Refused?

    var body: some View {
        Form {
            ServerChoice()
            AskingSection()
            wayIn
            quic
            path
        }
        .formStyle(.grouped)
        .asksServer()
        .whenChanged(tunnel.config) { refused = nil }
    }

    private var told: Bool { tunnel.config?.ways != nil }

    private var wayIn: some View {
        Section {
            Picker("Way in", selection: Binding(
                get: { tunnel.way },
                set: { w in
                    guard tunnel.ways.contains(w) else { return refused = .way(w) }
                    refused = nil
                    Task { await tunnel.setWay(w) }
                }
            )) {
                ForEach(TunnelConfiguration.Way.allCases, id: \.self) { w in
                    Text("\(w.title) (\(w.name))").tag(w)
                }
            }
            .choiceStyle()
            if case .way(let w) = refused {
                ProblemText(told ? "This server does not offer \(w.name)."
                                 : "The server has not said yet whether it offers \(w.name).")
            } else if let w = tunnel.config?.way, !tunnel.ways.contains(w) {
                ProblemText("This server no longer offers \(w.name). Roommate uses \(tunnel.way.name).")
            }
        } footer: {
            Text("Both are equally private. If Roommate does not connect from a network, try the other one."
                 + (tunnel.phase == .connected ? " Changing it reconnects Roommate." : ""))
                .settingsFooter()
        }
    }

    private var quic: some View {
        Section {
            Toggle("Use QUIC", isOn: Binding(
                get: { tunnel.offersQuic && tunnel.config?.quic ?? true },
                set: { on in
                    guard tunnel.offersQuic else { return refused = .quic }
                    refused = nil
                    Task { await tunnel.setQuic(on) }
                }
            ))
            .toggleStyle(.switch)
            if refused == .quic {
                ProblemText(tunnel.way != .websocket ? "QUIC works only with WebSocket."
                            : told ? "This server does not offer QUIC."
                                   : "The server has not said yet whether it offers QUIC.")
            }
        } footer: {
            Text("Usually faster. Turn it off on a network where Roommate connects but is slow: some networks carry UDP badly."
                 + (tunnel.phase == .connected && tunnel.offersQuic ? " Changing it reconnects Roommate." : ""))
                .settingsFooter()
        }
    }

    private var path: some View {
        Section {
            Picker("Connections travel as", selection: Binding(
                get: { tunnel.path },
                set: { p in
                    guard p == .tunnel || tunnel.summary?.offers?.streams != false else { return refused = .streams }
                    refused = nil
                    Task { await tunnel.setPath(p) }
                }
            )) {
                Text("Streams").tag(TunnelConfiguration.Path.streams)
                Text("Tunnel").tag(TunnelConfiguration.Path.tunnel)
            }
            .choiceStyle()
            if tunnel.summary?.offers?.streams == false {
                if refused == .streams {
                    ProblemText("This server does not offer streams.")
                } else if tunnel.config?.path == .streams {
                    ProblemText("This server no longer offers streams. Roommate uses the tunnel.")
                }
            }
        } footer: {
            Text((tunnel.path == .streams
                  ? "Each connection travels on its own, which is much faster on poor networks."
                  : "Everything travels as packets in one tunnel. Try it if something does not work with streams.")
                 + (tunnel.phase == .connected ? " Switching reconnects Roommate." : ""))
                .settingsFooter()
        }
    }
}

/// What goes through Roommate: everything, or services chosen from the server's list, which can be long.
struct TrafficView: View {
    @EnvironmentObject private var tunnel: TunnelController
    @State private var refused: TunnelConfiguration.Routing?
    @State private var search = ""
    @State private var onlyOn = false

    var body: some View {
        let chosen = Set(tunnel.chosenServices)
        let shown = shown(chosen)
        let choosing = (tunnel.several || tunnel.routing == .listed) && !tunnel.services.isEmpty
        Group {
            #if os(macOS)
            // The services are in a List, which makes rows as they are scrolled to: a Form makes all of
            // them at once, seconds for a long list. The search stays in view above it.
            VStack(spacing: 0) {
                Form {
                    ServerChoice()
                    AskingSection()
                    if tunnel.several { shared } else { choice }
                }
                .formStyle(.grouped)
                .scrollDisabled(choosing)
                .fixedSize(horizontal: false, vertical: choosing)
                if choosing {
                    HStack {
                        searchField
                        filter(chosen)
                        changeAll(shown, chosen)
                    }
                    .padding(.horizontal, 20)
                    .padding(.bottom, 8)
                    Divider()
                    List { rows(shown, chosen) }
                }
            }
            #else
            List {
                ServerChoice()
                AskingSection()
                if tunnel.several { shared } else { choice }
                if choosing {
                    Section {
                        searchField
                        HStack {
                            filter(chosen)
                            Spacer()
                            changeAll(shown, chosen)
                        }
                    }
                    Section { rows(shown, chosen) }
                }
            }
            #endif
        }
        .asksServer()
        .whenChanged(tunnel.config) { refused = nil }
    }

    private var searchField: some View {
        TextField("Search", text: $search, prompt: Text("Search \(tunnel.services.count) services"))
            .labelsHidden()
            #if os(macOS)
            .textFieldStyle(.roundedBorder)
            #endif
    }

    private func filter(_ chosen: Set<String>) -> some View {
        Picker("Show", selection: $onlyOn) {
            Text("All").tag(false)
            Text("On (\(chosen.count))").tag(true)
        }
        .pickerStyle(.segmented)
        .labelsHidden()
        .fixedSize()
    }

    /// For the services shown, so a search can be turned on or off at once.
    private func changeAll(_ shown: [ServiceCatalog.Service], _ chosen: Set<String>) -> some View {
        Menu("Change") {
            Button("Turn On \(shown.count) Shown") { set(shown.map(\.id), true) }
            Button("Turn Off \(shown.count) Shown") { set(shown.map(\.id), false) }
                .disabled(chosen.subtracting(shown.map(\.id)).isEmpty)
        }
        .fixedSize()
        .disabled(shown.isEmpty)
    }

    @ViewBuilder private func rows(_ shown: [ServiceCatalog.Service], _ chosen: Set<String>) -> some View {
        ForEach(shown) { s in
            Toggle(isOn: Binding(get: { chosen.contains(s.id) }, set: { set([s.id], $0) })) {
                Text(s.name).frame(maxWidth: .infinity, alignment: .leading)
            }
            .toggleStyle(.switch)
            .controlSize(.small)
            .disabled(chosen == [s.id])
            .help(chosen == [s.id] ? "At least one service stays on." : "")
        }
        if shown.isEmpty {
            Text("Nothing matches “\(search)”.").foregroundStyle(.secondary)
        }
        if chosen.count == 1 {
            Text("At least one service stays on.").settingsFooter()
        }
    }

    /// With several servers there is nothing to choose but the services of each.
    private var shared: some View {
        Section {
            Text(tunnel.summary?.offers?.everything == true
                 ? "This server has no list of services: it carries every site that no server above it has."
                 : tunnel.services.isEmpty
                 ? "This server has not said yet which services it has."
                 : "The services below go to this server, unless one above it in Servers has them too.")
                .settingsFooter()
        }
    }

    private var choice: some View {
        Section {
            Picker("Send through Roommate", selection: Binding(
                get: { tunnel.routing },
                set: { r in
                    guard problem(r) == nil else { return refused = r }
                    refused = nil
                    Task { await tunnel.setRouting(r) }
                }
            )) {
                Text("Chosen services").tag(TunnelConfiguration.Routing.listed)
                Text("Everything").tag(TunnelConfiguration.Routing.full)
            }
            .choiceStyle()
            if let problem = refused.flatMap(problem) ?? problem(tunnel.routing) { ProblemText(problem) }
        } footer: {
            Text((tunnel.routing == .listed
                  ? "Only the services you choose go through Roommate. Everything else goes directly, at full speed."
                  : "All traffic from this device goes through Roommate.")
                 + (tunnel.phase == .connected ? " Switching between the two reconnects Roommate." : ""))
                .settingsFooter()
        }
    }

    /// Why this server cannot do it, or nil.
    private func problem(_ r: TunnelConfiguration.Routing) -> String? {
        guard let offers = tunnel.summary?.offers else { return nil }
        switch r {
        case .full where !offers.everything:
            return "This server carries only the services in its list. With Everything, other sites would not open. Use Chosen services."
        case .listed where offers.everything:
            return "This server has no list of services: it carries everything. Use Everything."
        default: return nil
        }
    }

    private func shown(_ chosen: Set<String>) -> [ServiceCatalog.Service] {
        let words = search.trimmingCharacters(in: .whitespaces)
        return tunnel.services.filter {
            (!onlyOn || chosen.contains($0.id)) && (words.isEmpty || $0.name.localizedCaseInsensitiveContains(words))
        }
    }

    private func set(_ ids: [String], _ on: Bool) { Task { await tunnel.setServices(ids, on: on) } }
}

/// Which server the settings below are about, when there are several.
struct ServerChoice: View {
    @EnvironmentObject private var tunnel: TunnelController

    var body: some View {
        if tunnel.servers.count > 1 {
            Section {
                Picker("Server", selection: Binding(get: { tunnel.selected?.id }, set: { tunnel.selectedID = $0 })) {
                    ForEach(tunnel.servers) { Text(tunnel.name($0)).tag(Optional($0.id)) }
                }
            }
        }
    }
}

/// While the server has not said what it offers: that it is being asked, or why that did not work.
struct AskingSection: View {
    @EnvironmentObject private var tunnel: TunnelController

    var body: some View {
        if tunnel.phase == .disconnected && tunnel.asking && tunnel.config?.ways == nil {
            Section {
                HStack(spacing: 8) {
                    ProgressView().controlSize(.small)
                    Text("Asking the server what it offers…").foregroundStyle(.secondary)
                }
            }
        } else if tunnel.phase == .disconnected, !tunnel.asking, let error = tunnel.askError {
            Section {
                LabeledContent {
                    Button("Try Again") { Task { await tunnel.ask(again: true) } }
                } label: {
                    ProblemText(error)
                }
            }
        }
    }
}

private struct AsksServer: ViewModifier {
    @EnvironmentObject private var tunnel: TunnelController
    // Also when the VPN turns off, or the app has just started, while this is open.
    func body(content: Content) -> some View {
        content.task(id: "\(tunnel.phase) \(tunnel.config?.profile.hashValue ?? 0)") { await tunnel.ask() }
    }
}

extension View {
    /// Keeps what the server offers fresh while this is open.
    func asksServer() -> some View { modifier(AsksServer()) }
}

/// Something the server said no to, or that does not work.
struct ProblemText: View {
    var text: String
    init(_ text: String) { self.text = text }
    var body: some View {
        Label { Text(text).fixedSize(horizontal: false, vertical: true) } icon: {
            Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Theme.busy)
        }
        .font(.callout)
    }
}

/// The servers the app uses, in the order that decides which one gets a site that several of them have.
struct SavedServersView: View {
    @EnvironmentObject private var tunnel: TunnelController
    @EnvironmentObject private var servers: ServerManager
    @State private var removing: SavedServer?
    @State private var adding = false

    var body: some View {
        List {
            Section {
                ForEach(tunnel.servers) { row($0) }
                    .onMove { from, to in Task { await tunnel.move(from: from, to: to) } }
            } footer: {
                if tunnel.servers.count > 1 { footer }
            }
            Section {
                Button("Add a Server…") { adding = true }
            } footer: {
                Text("A new link for a server that is here replaces its profile.").settingsFooter()
            }
        }
        .sheet(isPresented: $adding) {
            VStack {
                ImportView()
                Button("Cancel") { adding = false }.padding(.top, 8)
            }
            .padding(.vertical, 20)
            .frame(width: 340)
            .environmentObject(tunnel)
            .environmentObject(servers)
            .whenChanged(tunnel.servers.map(\.config.profile)) { adding = false }
        }
        .confirmationDialog("Remove \(removing.map(tunnel.name) ?? "this server")?",
                            isPresented: Binding(get: { removing != nil }, set: { if !$0 { removing = nil } }),
                            presenting: removing) { s in
            Button("Remove", role: .destructive) { Task { await tunnel.remove(s.id) } }
        } message: { _ in
            Text("Roommate forgets the profile. You need the import link or file to add it again.")
        }
    }

    private var footer: some View {
        Text("""
             Drag to change the order. A site goes to the first server that has it; a site that none has goes directly. \
             If that server is down, the next one that has the site takes over; if there is none, the site does not open.
             """
             + (tunnel.using.count == TunnelController.mostOn ? " At most \(TunnelController.mostOn) can be on." : ""))
            .settingsFooter()
    }

    private func row(_ s: SavedServer) -> some View {
        HStack(spacing: 10) {
            VStack(alignment: .leading, spacing: 2) {
                Text(tunnel.name(s))
                if let words = tunnel.words(s) {
                    Text(words).font(.caption).foregroundStyle(.secondary)
                }
                if s.on, tunnel.several {
                    if tunnel.unknown(s) {
                        Text("Its services are not known until it has been reached once. Until then no site goes to it.")
                            .font(.caption).foregroundStyle(Theme.busy).fixedSize(horizontal: false, vertical: true)
                    } else if !s.takesOver {
                        Text("Does not take over from others").font(.caption).foregroundStyle(.secondary)
                    }
                }
            }
            Spacer(minLength: 0)
            if tunnel.servers.count > 1 {
                Toggle("On", isOn: Binding(get: { s.on }, set: { on in Task { await tunnel.setOn(s.id, on) } }))
                    .labelsHidden()
                    .toggleStyle(.switch)
                    .controlSize(.small)
                    .disabled(s.on ? !tunnel.several : tunnel.using.count >= TunnelController.mostOn)
                    .help(s.on && !tunnel.several ? "At least one server stays on." : "")
                    .accessibilityLabel("Use \(tunnel.name(s))")
            }
            Menu {
                if tunnel.servers.count > 1 {
                    Toggle("May Take Over from Others", isOn: Binding(
                        get: { s.takesOver }, set: { over in Task { await tunnel.setTakesOver(s.id, over) } }))
                    Divider()
                }
                Button("Remove…", role: .destructive) { removing = s }
            } label: {
                Image(systemName: "ellipsis.circle")
            }
            .menuStyle(.borderlessButton)
            .menuIndicator(.hidden)
            .fixedSize()
            .accessibilityLabel("More for \(tunnel.name(s))")
        }
        .padding(.vertical, 2)
    }
}

extension TunnelConfiguration.Way {
    /// What the user sees: what the way does, not what it is called.
    var title: String {
        switch self {
        case .reality: "Looks like a visit to another website"
        case .websocket: "An ordinary HTTPS connection"
        }
    }
    var name: String {
        switch self {
        case .reality: "REALITY"
        case .websocket: "WebSocket"
        }
    }
}

extension View {
    func settingsFooter() -> some View {
        font(.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            .multilineTextAlignment(.leading)
            .frame(maxWidth: .infinity, alignment: .leading)
    }
}

struct DiagnosticsView: View {
    @EnvironmentObject private var tunnel: TunnelController

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            ScrollView {
                Text(lines.isEmpty ? "No log yet. The tunnel keeps its recent log while it runs." : lines.joined(separator: "\n"))
                    .font(.system(.caption, design: .monospaced))
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(8)
            }
            .background(RoundedRectangle(cornerRadius: 8).fill(.quaternary))
            HStack {
                if let s = tunnel.snapshot?.status, let t = s.transport, !t.isEmpty, tunnel.phase == .connected {
                    Text("Connected over \(Self.connection(t))").font(.caption).foregroundStyle(.secondary)
                }
                Spacer()
                Button("Copy Report") { copyReport() }
            }
        }
        .padding(4)
    }

    private var lines: [String] { tunnel.snapshot?.log ?? [] }

    static func connection(_ t: String) -> String {
        switch t {
        case "reality": "REALITY"
        case "ws": "WebSocket"
        case "quic": "QUIC"
        default: t
        }
    }

    #if os(macOS)
    private static let system = "macOS"
    #else
    private static let system = "iOS"
    #endif

    /// The system, the state and the recent log: no secrets from the profile.
    private func copyReport() {
        var report = [
            "Roommate",
            "\(Self.system) \(ProcessInfo.processInfo.operatingSystemVersionString)",
            "State: \(tunnel.phase.words)",
        ]
        for s in tunnel.using {
            let over = tunnel.status(s).flatMap { $0.state == "connected" ? $0.transport : nil }
            report.append("Server: \(tunnel.words(s) ?? "not used now")\(over.map { " over \(Self.connection($0))" } ?? "")")
        }
        if let e = tunnel.snapshot?.status.error, !e.isEmpty { report.append("Last error: \(e)") }
        if let p = tunnel.problem ?? tunnel.ended?.text { report.append("Problem: \(p)") }
        report.append("")
        report += lines
        #if os(macOS)
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(report.joined(separator: "\n"), forType: .string)
        #else
        UIPasteboard.general.string = report.joined(separator: "\n")
        #endif
    }
}
