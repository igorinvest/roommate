import SwiftUI

// MARK: - Settings

/// The server's settings as classic preference panes: a list of panes on the left, a form on the
/// right. Each setting has a plain label, the control its kind needs and a few words on what it does;
/// the raw key is in the tooltip. Changes save on Return or when the field is left, like System
/// Settings; one banner then offers the restart, another the new links.
struct ServerSettingsView: View {
    @EnvironmentObject private var manager: ServerManager
    var server: ServerInfo

    struct Row: Identifiable {
        var setting: SettingRow
        var text: String
        var error: String?
        var id: String { setting.key }
        /// What applies now: the value in the file, else the default.
        var value: String { setting.set ? setting.text : setting.default }

        init(_ setting: SettingRow) {
            self.setting = setting
            text = setting.set ? setting.text : setting.default
        }
    }

    enum Pane: String, CaseIterable, Identifiable {
        case website, traffic, advanced
        var id: String { rawValue }
        var title: String {
            switch self {
            case .website: "Website"
            case .traffic: "Traffic"
            case .advanced: "Advanced"
            }
        }
        var symbol: String {
            switch self {
            case .website: "globe"
            case .traffic: "arrow.left.arrow.right"
            case .advanced: "gearshape.2"
            }
        }
        var intro: String {
            switch self {
            case .website: "What this server looks like from outside. It decides how devices connect."
            case .traffic: "What goes through the VPN, and what devices may reach through it."
            case .advanced: "Roommate fills these in. Most servers never change them. Everything else is in server.toml on the server."
            }
        }
    }

    @State private var rows: [Row] = []
    @State private var certificate: ServerCertificate?
    @State private var loading = true
    @State private var website: ServerWebsite?
    @State private var pane: Pane = .website
    @State private var restart: SettingChanged?
    @State private var restarting = false
    /// Users who need a new import link after a change that goes into client configurations.
    @State private var newLinks: [String] = []
    @State private var sharing: String?
    @State private var confirming: Pending?
    @FocusState private var focused: String?

    /// A change that breaks users' links, waiting for the operator to confirm it.
    struct Pending: Identifiable {
        var key: String
        var label: String
        var request: [String: String]
        var id: String { key }
    }

    var body: some View {
        VStack(spacing: 0) {
            // Without fixedSize: at the narrow widths macOS measures the window with, such text is
            // taller than the screen and pushes everything out of the window.
            Group {
                if let restart { restartBanner(restart) }
                if !newLinks.isEmpty { newLinksBanner }
            }
            .layoutPriority(1)
            if loading {
                ProgressView("Reading the settings…").frame(maxWidth: .infinity, maxHeight: .infinity)
            } else {
                #if os(macOS)
                HStack(spacing: 0) {
                    List(selection: Binding(get: { pane }, set: { if let p = $0 { pane = p } })) {
                        ForEach(panes) { p in
                            Label(p.title, systemImage: p.symbol).tag(p)
                        }
                    }
                    .listStyle(.sidebar)
                    .frame(width: 190)
                    Divider()
                    paneForm(pane)
                }
                #else
                List(panes) { p in
                    NavigationLink { paneForm(p).navigationTitle(p.title) } label: {
                        Label(p.title, systemImage: p.symbol)
                    }
                }
                #endif
            }
        }
        .task { await load() }
        .onChange(of: focused) { [focused] _ in
            // Leaving a field saves it, as Return does.
            if let left = focused { Task { await save(left) } }
        }
        .sheet(item: Binding(get: { sharing.map(UsersView.Shared.init) }, set: { sharing = $0?.name })) { s in
            ShareView(server: server, name: s.name).environmentObject(manager)
        }
        .confirmationDialog(
            "Change \(confirming?.label ?? "this")?",
            isPresented: Binding(get: { confirming != nil }, set: { if !$0 { confirming = nil } }),
            presenting: confirming
        ) { c in
            Button("Change It") { Task { await change(c.key, c.request) } }
            Button("Cancel", role: .cancel) { revert(c.key) }
        } message: { _ in
            Text("This setting is part of every user's link. After the restart their current links stop working, and you send each of them a new one.")
        }
    }

    // MARK: Panes

    @ViewBuilder
    private func paneForm(_ pane: Pane) -> some View {
        Form {
            Section {
            } footer: {
                Text(pane.intro).settingsFooter()
            }
            switch pane {
            case .website:
                if let website {
                    WebsiteSection(server: server, now: website, certificate: certificate,
                                   source: value("websocket.certificate"), files: value("websocket.cert")) { c in
                        noted(c)
                        await load()
                    }
                } else {
                    Label("The configuration on the server has an error, so this cannot be shown.", systemImage: "exclamationmark.triangle")
                }
            case .traffic, .advanced:
                Section { fields(rows(in: pane)) }
            }
        }
        .formStyle(.grouped)
    }

    private func value(_ key: String) -> String { rows.first { $0.id == key }?.value ?? "" }

    private func rows(in pane: Pane) -> [Row] {
        rows.filter { $0.setting.pane == pane.rawValue && applies($0.id) }
    }

    /// A setting of something that is off is not shown.
    private func applies(_ key: String) -> Bool {
        switch key {
        case "reality.listen", "reality.target": return website?.reality == true
        // Behind a web server, WebSocket has no port of its own.
        case "websocket.address": return website?.websocket == true && value("websocket.certificate") != "web-server"
        case "tunnel.allowed_ports": return value("tunnel.only_allowed_ports") == "true"
        default: return true
        }
    }

    private var panes: [Pane] { Pane.allCases }

    private func fields(_ items: [Row]) -> some View {
        ForEach(items) { row in field(row) }
    }

    @ViewBuilder
    private func field(_ row: Row) -> some View {
        let s = row.setting
        VStack(alignment: .leading, spacing: 4) {
            HStack(alignment: .firstTextBaseline) {
                Text(s.label.nonEmpty ?? s.key)
                    .help(s.key)
                    .layoutPriority(1)
                Spacer()
                control(row)
                if s.set {
                    Button { Task { await change(s.key, ["do": "settings.unset"]) } } label: {
                        Image(systemName: "arrow.uturn.backward")
                    }
                    .buttonStyle(.borderless)
                    .help("Back to the default (\(s.default.isEmpty ? "empty" : s.default))")
                }
            }
            Text(s.explain.nonEmpty ?? s.help).settingsFooter()
            if let e = row.error { Text(e).font(.caption).foregroundStyle(.red) }
        }
        .padding(.vertical, 2)
    }

    @ViewBuilder
    private func control(_ row: Row) -> some View {
        let s = row.setting
        if s.kind == "boolean" {
            Toggle("", isOn: Binding(
                get: { row.value == "true" },
                set: { on in submit(s.key, on ? "true" : "false") }
            ))
            .labelsHidden()
            .toggleStyle(.switch)
        } else if !s.choices.isEmpty {
            Picker("", selection: Binding(get: { row.value }, set: { v in submit(s.key, v) })) {
                ForEach(s.choices, id: \.self) { Text($0).tag($0) }
            }
            .labelsHidden()
            .fixedSize()
        } else {
            HStack(spacing: 4) {
                // A long list wraps instead of being cut off.
                TextField("", text: binding(row.id), prompt: Text(s.set ? "none" : "not set"), axis: s.kind == "texts" ? .vertical : .horizontal)
                    .labelsHidden()
                    .multilineTextAlignment(.trailing)
                    .frame(maxWidth: s.kind == "integer" ? 90 : 280)
                    .focused($focused, equals: row.id)
                    .onSubmit { Task { await save(row.id) } }
                if let unit = s.unit.nonEmpty { Text(unit).foregroundStyle(.secondary) }
            }
        }
    }

    // MARK: Banners

    private var newLinksBanner: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(alignment: .firstTextBaseline) {
                Image(systemName: "link.badge.plus")
                Text("Users need new links. This change goes into their links: after the restart, their current links stop working. Send each user a new one.")
                    .font(.callout)
                Spacer()
                Button("Done") { newLinks = [] }
            }
            ScrollView(.horizontal, showsIndicators: false) {
                HStack {
                    ForEach(newLinks, id: \.self) { name in
                        Button("Share \(name)…") { sharing = name }
                    }
                }
            }
        }
        .padding(10)
        .background(Theme.busy.opacity(0.15))
    }

    private func restartBanner(_ c: SettingChanged) -> some View {
        HStack {
            Image(systemName: "arrow.triangle.2.circlepath")
            Text("Changes take effect when Roommate restarts on the server. Restarting disconnects everyone for a few seconds.")
                .font(.callout)
            Spacer()
            if c.can_restart {
                Button("Restart Now") { Task { await restartNow() } }.disabled(restarting)
            } else {
                Button("Copy Command") { copyToClipboard(c.restart_command) }
                    .help("Run this on the server: the app may run only roommated with sudo")
            }
        }
        .padding(10)
        .background(Theme.busy.opacity(0.15))
    }

    // MARK: Changing

    private func binding(_ id: String) -> Binding<String> {
        Binding(get: { rows.first { $0.id == id }?.text ?? "" }, set: { v in
            if let i = rows.firstIndex(where: { $0.id == id }) { rows[i].text = v }
        })
    }

    private func load() async {
        loading = rows.isEmpty
        defer { loading = false }
        do {
            let r: SettingRows = try await manager.send(["do": "settings.list", "server": server.id])
            rows = r.settings.map { Row($0) }
            certificate = r.certificate
            website = r.website
        } catch {
            manager.lastError = error.localizedDescription
        }
    }

    /// Saves a text field if it changed.
    private func save(_ id: String) async {
        guard let row = rows.first(where: { $0.id == id }), row.text != row.value else { return }
        submit(id, row.text)
    }

    /// Sends a new value; one that breaks users' links is confirmed first.
    private func submit(_ key: String, _ value: String) {
        guard let row = rows.first(where: { $0.id == key }) else { return }
        let request = ["do": "settings.set", "value": value]
        if row.setting.links {
            confirming = Pending(key: key, label: row.setting.label.nonEmpty ?? key, request: request)
        } else {
            Task { await change(key, request) }
        }
    }

    private func revert(_ key: String) {
        if let i = rows.firstIndex(where: { $0.id == key }) { rows[i].text = rows[i].value }
    }

    private func change(_ key: String, _ request: [String: String]) async {
        var r: [String: Any] = request
        r["server"] = server.id
        r["setting"] = key
        do {
            let c: SettingChanged = try await manager.send(r)
            if let i = rows.firstIndex(where: { $0.id == key }) {
                // The reply carries the value; the words come from the list.
                var s = rows[i].setting
                s.set = c.set
                s.text = c.text
                rows[i] = Row(s)
            }
            noted(c)
        } catch {
            if let i = rows.firstIndex(where: { $0.id == key }) { rows[i].error = words(error, for: key) }
        }
    }

    /// Shows what a saved change still needs: the restart, and new links.
    private func noted(_ c: SettingChanged) {
        if c.restart_needed { restart = c }
        if c.new_links {
            for name in c.users where !newLinks.contains(name) { newLinks.append(name) }
        }
    }

    /// Turning on a way in can fail over another setting, such as a missing website: name that one.
    private func words(_ error: Error, for key: String) -> String {
        guard let e = error as? ManagerFailure, !e.key.isEmpty, e.key != key else { return error.localizedDescription }
        guard let other = rows.first(where: { $0.id == e.key })?.setting else { return "\(e.key): \(e.message)" }
        return "\(other.label.nonEmpty ?? e.key) (\(Pane(rawValue: other.pane)?.title ?? "server.toml, \(e.key)")): \(e.message)"
    }

    private func restartNow() async {
        restarting = true
        defer { restarting = false }
        do {
            try await manager.run(["do": "servers.restart", "server": server.id])
            restart = nil
        } catch {
            manager.lastError = error.localizedDescription
        }
    }
}

extension String {
    var nonEmpty: String? { isEmpty ? nil : self }
}
