import SwiftUI

/// The operator's view: the servers on the left, the chosen one on the right.
struct ServersView: View {
    @EnvironmentObject private var manager: ServerManager
    @State private var selection: String?
    @State private var adding = false
    @State private var severalAdd = false

    var body: some View {
        NavigationSplitView {
            List(selection: $selection) {
                ForEach(manager.servers) { s in
                    ServerRow(server: s).tag(s.id)
                }
                .onMove { from, to in
                    guard let i = from.first else { return }
                    let id = manager.servers[i].id
                    Task { await manager.perform(["do": "servers.move", "server": id, "to": to > i ? to - 1 : to]) }
                }
            }
            .navigationTitle("Servers")
            #if os(macOS)
            .navigationSplitViewColumnWidth(min: 240, ideal: 280)
            #endif
            .toolbar {
                ToolbarItemGroup {
                    Button { adding = true } label: { Label("Add Server", systemImage: "plus") }
                        .help("Add a server")
                    Button { Task { await manager.perform(["do": "servers.refresh"]) } } label: {
                        Label("Refresh", systemImage: "arrow.clockwise")
                    }
                    .help("Check every server again")
                    .keyboardShortcut("r")
                    if manager.servers.count > 1 {
                        Button { severalAdd = true } label: { Label("Add User to Several", systemImage: "person.2.badge.plus") }
                            .help("Add one user to several servers")
                    }
                }
            }
            .overlay {
                if manager.servers.isEmpty {
                    VStack(spacing: 10) {
                        Text("No servers yet").font(.headline)
                        Button("Add a Server…") { adding = true }
                    }
                }
            }
        } detail: {
            if let id = selection, manager.server(id) != nil {
                ServerDetailView(id: id).id(id)
            } else {
                Text("Choose a server")
                    .foregroundStyle(.secondary)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .sheet(isPresented: $adding) {
            AddServerView { id in selection = id }.environmentObject(manager)
        }
        .sheet(isPresented: $severalAdd) {
            SeveralAddView().environmentObject(manager)
        }
        .task {
            if selection == nil { selection = manager.servers.first?.id }
            await manager.perform(["do": "servers.refresh"])
        }
        .whenChanged(manager.servers.map(\.id)) {
            if let id = selection, manager.server(id) == nil { selection = nil }
            if selection == nil { selection = manager.servers.first?.id }
        }
        .alert("Something went wrong", isPresented: Binding(get: { manager.lastError != nil }, set: { if !$0 { manager.lastError = nil } })) {
            Button("OK") { manager.lastError = nil }
        } message: {
            Text(manager.lastError ?? "")
        }
        #if os(macOS)
        .frame(minWidth: 760, minHeight: 500)
        #endif
    }
}

struct ServerRow: View {
    var server: ServerInfo

    var body: some View {
        VStack(alignment: .leading, spacing: 3) {
            HStack {
                Text(server.name).font(.headline)
                if !server.label.isEmpty {
                    Text(server.label)
                        .font(.caption)
                        .padding(.horizontal, 5)
                        .background(Capsule().fill(.quaternary))
                }
                Spacer()
                StateDot(server: server)
            }
            Text(line)
                .font(.caption)
                .foregroundStyle(.secondary)
                .lineLimit(1)
        }
        .padding(.vertical, 2)
    }

    private var line: String {
        var parts = [server.stateWords]
        if server.ready {
            parts.append("\(server.users) users")
            if server.state == "running" { parts.append("\(server.connected_now) connected") }
            let total = server.month.up + server.month.down
            if total > 0 { parts.append(byteWords(total) + " this month") }
        }
        return parts.joined(separator: " · ")
    }
}

struct StateDot: View {
    var server: ServerInfo

    var body: some View {
        Group {
            if server.state == "checking" {
                ProgressView().controlSize(.mini)
            } else {
                Circle().fill(color).frame(width: 9, height: 9)
            }
        }
        .help(server.stateWords)
        .accessibilityLabel(server.stateWords)
    }

    private var color: Color {
        switch server.state {
        case "running": return Theme.on
        case "broken", "unreachable": return .red
        default: return Theme.busy
        }
    }
}
