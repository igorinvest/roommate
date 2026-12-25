import SwiftUI

/// One server: its state, and its users, settings, services and access.
struct ServerDetailView: View {
    @EnvironmentObject private var manager: ServerManager
    let id: String

    enum Page: String, CaseIterable, Identifiable {
        case overview = "Overview", users = "Users", settings = "Settings", services = "Services", access = "Access"
        var id: String { rawValue }
    }

    @State private var page: Page = .overview
    @State private var editing = false
    @State private var forgetting = false

    var body: some View {
        if let server = manager.server(id) {
            VStack(spacing: 0) {
                header(server)
                Picker("Page", selection: $page) {
                    ForEach(Page.allCases) { Text($0.rawValue).tag($0) }
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .padding(.horizontal, 16)
                .padding(.bottom, 8)
                .disabled(!server.ready)
                Divider()
                Group {
                    if !server.ready || page == .overview {
                        OverviewView(server: server)
                    } else {
                        switch page {
                        case .overview: EmptyView()
                        case .users: UsersView(server: server)
                        case .settings: ServerSettingsView(server: server)
                        case .services: ServerServicesView(server: server)
                        case .access: AccessView(server: server)
                        }
                    }
                }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
            .sheet(isPresented: $editing) {
                EditServerView(server: server).environmentObject(manager)
            }
            .confirmationDialog("Forget \(server.name)?", isPresented: $forgetting) {
                Button("Forget", role: .destructive) {
                    Task { await manager.perform(["do": "servers.remove", "server": server.id]) }
                }
            } message: {
                Text("The app stops managing this server. Nothing changes on the server, and its users keep working.")
            }
        }
    }

    private func header(_ s: ServerInfo) -> some View {
        HStack(alignment: .firstTextBaseline) {
            VStack(alignment: .leading, spacing: 2) {
                Text(s.name).font(.title2.bold())
                Text("\(s.user)@\(s.host)\(s.port == 22 ? "" : ":\(s.port)") · \(s.stateWords)")
                    .font(.callout)
                    .foregroundStyle(.secondary)
            }
            Spacer()
            Button { Task { await manager.perform(["do": "servers.refresh", "server": s.id]) } } label: {
                Image(systemName: "arrow.clockwise")
            }
            .buttonStyle(.borderless)
            .help("Check again")
            Menu {
                Button("Edit Name and Label…") { editing = true }
                Button("Forget Server…", role: .destructive) { forgetting = true }
            } label: {
                Image(systemName: "ellipsis.circle")
            }
            .menuStyle(.borderlessButton)
            .fixedSize()
        }
        .padding(16)
    }
}

// MARK: - Overview

struct OverviewView: View {
    @EnvironmentObject private var manager: ServerManager
    var server: ServerInfo

    @State private var selftest: SelfTest?
    @State private var testing = false
    @State private var starting = false

    private func refresh() { Task { await manager.perform(["do": "servers.refresh", "server": server.id]) } }

    var body: some View {
        Form {
            switch server.state {
            case "checking":
                Section { ProgressView("Checking…") }
            case "unreachable":
                Section("Cannot reach the server") {
                    Text(server.message).fixedSize(horizontal: false, vertical: true)
                    Button("Try Again", action: refresh)
                }
            case "needs_sudo":
                Section("The login needs sudo for roommated") {
                    Text("\(server.user) is not root and sudo asks for a password. As root on the server, add this line to /etc/sudoers.d/roommated:")
                        .fixedSize(horizontal: false, vertical: true)
                    copyable(server.sudoers_line)
                    Text("Then check again. Or add the server with the root login.")
                        .font(.caption).foregroundStyle(.secondary)
                    Button("Check Again") {
                        Task { await manager.perform(["do": "servers.recheck_sudo", "server": server.id]) }
                    }
                }
            case "not_installed":
                Section("Roommate is not installed on this server") {
                    Text("Build the roommated package from the Roommate source and install it on the server (see docs/server.md, “1. Build and install”, or docs/packages.md to build it on another computer). Then check again.")
                        .fixedSize(horizontal: false, vertical: true)
                    Button("Check Again", action: refresh)
                }
            case "not_set_up":
                Section("The server has no configuration") {
                    Text("This makes a new one, with new keys. On the server:")
                    copyable("sudo roommated setup && sudo roommated restart")
                    Button("Check Again", action: refresh)
                }
            case "broken":
                Section("The configuration file has an error") {
                    if let e = server.status?.error {
                        LabeledContent("File", value: e.file)
                        Text([e.key, e.message].filter { !$0.isEmpty }.joined(separator: ": "))
                            .font(.system(.callout, design: .monospaced))
                            .textSelection(.enabled)
                    }
                    Text("Fix it in the file on the server.").font(.caption).foregroundStyle(.secondary)
                    Button("Check Again", action: refresh)
                }
            default:
                if let s = server.status { details(s) }
            }
        }
        .formStyle(.grouped)
    }

    @ViewBuilder
    private func details(_ s: ServerStatus) -> some View {
        if !s.running {
            Section("Roommate is not running") {
                Text("Clients cannot connect until it runs. Starting it checks the configuration first.")
                    .fixedSize(horizontal: false, vertical: true)
                HStack {
                    Button("Start") { Task { await start() } }.disabled(starting)
                    if starting { ProgressView().controlSize(.small) }
                }
            }
        }
        Section {
            LabeledContent("Service", value: s.running ? "Running" : "Stopped (\(s.service))")
            if s.running, s.uptime_s > 0 { LabeledContent("Up for", value: duration(s.uptime_s)) }
            if let r = s.reality {
                LabeledContent("REALITY", value: "port \(r.port), looks like \(r.server_name)")
            }
            if let w = s.websocket {
                LabeledContent("WebSocket", value: (w.domain.isEmpty ? w.listen : w.domain) + w.path + (w.tls ? " (TLS)" : ""))
            }
            if let q = s.quic { LabeledContent("QUIC", value: "UDP port \(q.port)") }
            if !s.routing.isEmpty {
                LabeledContent("Routing", value: s.routing == "full" ? "Everything" : "Chosen services")
            }
        }
        Section {
            LabeledContent("Users", value: "\(s.users.count) (\(s.users.filter(\.enabled).count) enabled)")
            if s.running {
                LabeledContent("Connected now", value: "\(server.connected_now)")
                LabeledContent("Sessions", value: "\(s.sessions)")
            }
            LabeledContent("This month\(s.month.isEmpty ? "" : " (\(s.month))")",
                           value: "\(byteWords(server.month.up)) up, \(byteWords(server.month.down)) down")
        }
        if !s.warnings.isEmpty {
            Section("Warnings") {
                ForEach(s.warnings, id: \.self) { Label($0, systemImage: "exclamationmark.triangle") }
            }
        }
        Section {
            HStack {
                Button("Run Self-Test") { Task { await runSelftest() } }.disabled(testing)
                if testing { ProgressView().controlSize(.small) }
            }
            if let t = selftest {
                ForEach(Array(t.checks.enumerated()), id: \.offset) { _, c in
                    Label(c.text, systemImage: c.result == "ok" ? "checkmark.circle" : c.result == "warn" ? "exclamationmark.triangle" : "xmark.octagon")
                        .foregroundStyle(c.result == "fail" ? .red : .primary)
                }
            }
        }
    }

    private func copyable(_ s: String) -> some View {
        HStack {
            Text(s).font(.system(.callout, design: .monospaced)).textSelection(.enabled)
            Spacer()
            Button("Copy") { copyToClipboard(s) }
        }
    }

    private func duration(_ s: Int64) -> String {
        let d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60
        if d > 0 { return "\(d) d \(h) h" }
        if h > 0 { return "\(h) h \(m) min" }
        return "\(m) min"
    }

    private func start() async {
        starting = true
        defer { starting = false }
        do {
            try await manager.run(["do": "servers.restart", "server": server.id])
        } catch {
            manager.lastError = error.localizedDescription
        }
    }

    private func runSelftest() async {
        testing = true
        defer { testing = false }
        do {
            selftest = try await manager.send(["do": "servers.selftest", "server": server.id])
        } catch {
            manager.lastError = error.localizedDescription
        }
    }
}

// MARK: - Edit

struct EditServerView: View {
    @EnvironmentObject private var manager: ServerManager
    @Environment(\.dismiss) private var dismiss
    var server: ServerInfo

    @State private var name = ""
    @State private var label = ""
    @State private var address = ""
    @State private var error: String?

    var body: some View {
        VStack(spacing: 0) {
            Form {
                TextField("Name", text: $name)
                TextField("Label", text: $label, prompt: Text("family, work…"))
                TextField("Address in links", text: $address, prompt: Text(server.host))
                Text("The address users' devices connect to, when it differs from the SSH address (a domain, or a public address in front of the server).")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                LabeledContent("Identity", value: server.fingerprint).font(.caption)
                LabeledContent("Key", value: server.key)
                if let error { Text(error).foregroundStyle(.red) }
            }
            .formStyle(.grouped)
            HStack {
                Spacer()
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Button("Save") {
                    Task {
                        do {
                            try await manager.run(["do": "servers.update", "server": server.id, "name": name,
                                                   "label": label, "address": address])
                            dismiss()
                        } catch {
                            self.error = error.localizedDescription
                        }
                    }
                }
                .keyboardShortcut(.defaultAction)
            }
            .padding(14)
        }
        #if os(macOS)
        .frame(width: 460)
        #endif
        .onAppear {
            name = server.name
            label = server.label
            address = server.client_address
        }
    }
}
