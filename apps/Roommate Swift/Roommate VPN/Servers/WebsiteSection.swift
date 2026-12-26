import SwiftUI
import UniformTypeIdentifiers

// MARK: - Website

/// What visitors to the server see. That one choice, with a name for it, decides the ways in, so it saves
/// several settings at once. The server checks them first and says what does not work.
struct WebsiteSection: View {
    @EnvironmentObject private var manager: ServerManager
    var server: ServerInfo
    var now: ServerWebsite
    var certificate: ServerCertificate?
    /// websocket.certificate: web-server, roommate or files
    var source: String
    /// websocket.cert, when the operator named files on the server
    var files: String
    var changed: (SettingChanged) async -> Void

    /// Where your own site is. front: Roommate has port 443 and your site a local port. beside: your site has 443
    /// and Roommate another port. path: your web server has 443 and passes a hidden path to Roommate.
    private enum Place { case front, beside, path }

    /// What the operator chooses here.
    private struct Choice: Equatable {
        /// own, other or none
        var kind = "none"
        /// Roommate's port, when no web server of yours is involved.
        var main = "443"
        /// Besides another website: WebSocket and QUIC, on a port of their own.
        var direct = true
        var directPort = ""
        var domain = ""
        var cover = ""
        var place = Place.front
        /// Roommate's port when your web server keeps 443.
        var listen = ""
        var port = "9443"
        /// The hidden path on your site, besides REALITY.
        var path = false
        var ownCertificate = false
        var quic = true
    }

    @State private var form = Choice()
    @State private var uploading = false
    @State private var uploaded = false
    @State private var saving = false
    @State private var confirming = false
    @State private var error: String?

    var body: some View {
        Group {
            Section("What do visitors see?") {
                Picker("What do visitors see?", selection: $form.kind) {
                    Text("My website, on this server").tag("own")
                    Text("Another website").tag("other")
                    Text("Nothing (Not Found)").tag("none")
                }
                .labelsHidden()
                .choiceStyle()
                Text(words).settingsFooter()
            }
            Section {
                switch form.kind {
                case "own":
                    name("Website", $form.domain, "www.example.com")
                    Picker("On port 443", selection: $form.place) {
                        Text("Roommate, my site behind it").tag(Place.front)
                        Text("My web server, Roommate on another port").tag(Place.beside)
                        Text("My web server, with a hidden path to Roommate").tag(Place.path)
                    }
                    if form.place == .front { name("My site's local port", $form.port, "9443") }
                    if form.place == .beside { name("Roommate's port", $form.listen, "8443") }
                    if form.place != .path {
                        Toggle("WebSocket too, on a hidden path of the site", isOn: $form.path).toggleStyle(.switch)
                    }
                    if form.place == .path || form.path { quicSwitch }
                case "other":
                    name("Website", $form.cover, "www.example.com")
                    name("Port", $form.main, "443")
                    Toggle("WebSocket too, on another port", isOn: $form.direct).toggleStyle(.switch)
                    if form.direct {
                        name("WebSocket port", $form.directPort, "8443")
                        quicSwitch
                    }
                default:
                    Picker("Certificate", selection: $form.ownCertificate) {
                        Text("Made by Roommate").tag(false)
                        Text("My own").tag(true)
                    }
                    if form.ownCertificate {
                        LabeledContent("Certificate and key") {
                            Button("Upload…") { uploading = true }
                        }
                    }
                    name(form.ownCertificate ? "Domain" : "Domain (optional)", $form.domain,
                         form.ownCertificate ? "vpn.example.com" : "not needed")
                    name("Port", $form.main, "443")
                    quicSwitch
                }
                if let error { Text(error).font(.caption).foregroundStyle(.red) }
                HStack {
                    if saving { ProgressView().controlSize(.small) }
                    Spacer()
                    Button("Save") { confirming = true }.disabled(!ready || saving || (form == current && !dropsFiles))
                }
            }
            if !now.nginx.isEmpty {
                Section("Your web server passes the hidden path to Roommate") {
                    Text("Add the lines for your web server to your site, then reload it. Roommate does not change its configuration.")
                        .settingsFooter()
                    lines("nginx", now.nginx)
                    lines("Caddy", now.caddy)
                }
            }
            Section("Now") {
                LabeledContent("Devices connect over", value: ways)
                LabeledContent("Port", value: String(now.listen))
                if let advice = now.advice.nonEmpty {
                    Label(advice, systemImage: "lightbulb").foregroundStyle(.secondary)
                }
                if let problem = now.problem.nonEmpty {
                    Label(problem, systemImage: "exclamationmark.triangle").foregroundStyle(Theme.busy)
                } else if let c = certificate {
                    if let problem = c.problem.nonEmpty {
                        Label(problem, systemImage: "exclamationmark.triangle").foregroundStyle(Theme.busy)
                    } else {
                        LabeledContent("Certificate", value: c.source == "file" ? "Your own" : "From \(c.source)")
                        if !c.names.isEmpty { LabeledContent("For", value: c.names.joined(separator: ", ")) }
                        LabeledContent("Valid until", value: Date(timeIntervalSince1970: TimeInterval(c.until)).formatted(date: .long, time: .omitted))
                        if !c.trusted {
                            Text("No public authority vouches for it, so users' links carry its fingerprint.").settingsFooter()
                        }
                    }
                }
            }
        }
        .onAppear { form = current }
        .onChange(of: now) { _ in form = current }
        .sheet(isPresented: $uploading) {
            CertificateUpload { pem in
                uploading = false
                Task {
                    await send(["do": "settings.certificate", "value": pem])
                    uploaded = error == nil
                }
            } cancel: { uploading = false }
        }
        .confirmationDialog("Change what visitors see?", isPresented: $confirming) {
            Button("Change It") { Task { await send(["do": "settings.set", "changes": changes]) } }
        } message: {
            Text("It takes effect when Roommate restarts. If users' links stop working with it, you get the list of who needs a new one.")
        }
    }

    private var quicSwitch: some View {
        Toggle("QUIC, a faster path over UDP", isOn: $form.quic).toggleStyle(.switch)
    }

    private func name(_ title: String, _ text: Binding<String>, _ prompt: String) -> some View {
        LabeledContent(title) {
            TextField("", text: text, prompt: Text(prompt))
                .labelsHidden()
                .multilineTextAlignment(.trailing)
                .autocorrectionDisabled()
                #if os(iOS)
                .textInputAutocapitalization(.never)
                .keyboardType(.URL)
                #endif
        }
    }

    private func lines(_ title: String, _ text: String) -> some View {
        DisclosureGroup(title) {
            Text(text).font(.system(.caption, design: .monospaced)).textSelection(.enabled)
                .frame(maxWidth: .infinity, alignment: .leading)
            Button("Copy") { copyToClipboard(text) }
        }
    }

    private var words: String {
        switch form.kind {
        case "own":
            switch form.place {
            case .front: "Roommate takes port 443 and passes visitors on to your site. Move your web server to the local port first."
            case .beside: "Your web server is not changed. Roommate shows the same site on its own port; open that port in the firewall. Some networks allow only port 443."
            case .path: "Your web server stays on port 443 and passes one hidden path to Roommate. You add a few lines to it; they are shown here after saving."
            }
        case "other": "A site you pick, somewhere else. Devices connect with REALITY; no domain or certificate of yours is needed. WebSocket on another port is a second way in; it does not show the site."
        default: "Devices connect to Roommate directly. A stranger can see that something answers here, but not what."
        }
    }

    private var ways: String {
        let on = [now.reality ? "REALITY" : nil, now.websocket ? "WebSocket" : nil, now.quic ? "QUIC" : nil].compactMap { $0 }
        return on.joined(separator: ", ")
    }

    private var ready: Bool {
        switch form.kind {
        case "own": !form.domain.isEmpty && UInt16(form.place == .beside ? form.listen : form.port) != nil
        case "other":
            !form.cover.isEmpty && UInt16(form.main) != nil &&
                (!form.direct || (UInt16(form.directPort) != nil && form.directPort != form.main))
        default: UInt16(form.main) != nil && (!form.ownCertificate || !form.domain.isEmpty)
        }
    }

    /// The form for what the server has now.
    private var current: Choice {
        var f = Choice()
        if now.free_port > 0 {
            f.directPort = String(now.free_port)
            f.listen = f.directPort
        }
        f.kind = now.kind
        if now.kind == "other" { f.cover = now.name } else { f.domain = now.name }
        if now.kind != "own" { f.main = String(now.listen) }
        if now.kind == "other" {
            f.direct = now.websocket
            if now.websocket_port > 0 { f.directPort = String(now.websocket_port) }
        }
        if now.kind == "own" { f.place = !now.reality ? .path : now.port == 443 ? .beside : .front }
        if now.port > 0 && now.port != 443 { f.port = String(now.port) }
        if now.listen != 443 { f.listen = String(now.listen) }
        f.path = now.kind == "own" && now.websocket
        f.ownCertificate = now.kind == "none" && source == "files"
        f.quic = now.quic || !now.websocket
        return f
    }

    /// Files named in server.toml go before an uploaded certificate, and would stay in use for QUIC behind
    /// a web server.
    private var dropsFiles: Bool {
        guard !files.isEmpty, source == "files" else { return false }
        return form.kind == "own" || (form.kind == "none" && form.ownCertificate && uploaded)
    }

    /// The settings the choice stands for.
    private var changes: [String: String] {
        let domain = form.domain.trimmingCharacters(in: .whitespaces)
        let cover = form.cover.trimmingCharacters(in: .whitespaces)
        let own = form.kind == "own"
        let reality = form.kind == "other" || (own && form.place != .path)
        let direct = form.kind == "none" || (form.kind == "other" && form.direct)
        let websocket = direct || (own && (form.place == .path || form.path))
        var c = ["reality.enabled": String(reality), "websocket.enabled": String(websocket),
                 "quic.enabled": String(websocket && form.quic)]
        if reality {
            c["reality.target"] = own ? "127.0.0.1:\(form.place == .front ? form.port : "443")" : "\(cover):443"
            c["reality.listen"] = "0.0.0.0:\(!own ? form.main : form.place == .front ? "443" : form.listen)"
            c["reality.server_names"] = own ? domain : cover
        }
        if websocket {
            c["websocket.domain"] = form.kind == "other" ? "" : domain
            c["websocket.certificate"] = own ? "web-server" : form.kind == "none" && form.ownCertificate ? "files" : "roommate"
        }
        if direct {
            let at = "0.0.0.0:\(form.kind == "other" ? form.directPort : form.main)"
            c["websocket.address"] = at
            c["quic.listen"] = at
        }
        if dropsFiles {
            c["websocket.cert"] = ""
            c["websocket.key"] = ""
        }
        return c
    }

    private func send(_ request: [String: Any]) async {
        saving = true
        error = nil
        defer { saving = false }
        var r = request
        r["server"] = server.id
        do {
            await changed(try await manager.send(r))
        } catch {
            self.error = error.localizedDescription
        }
    }
}

// MARK: - Certificate upload

/// Picks a certificate and its key on this device; they go to the server over SSH.
struct CertificateUpload: View {
    var upload: (String) -> Void
    var cancel: () -> Void

    private enum Part { case certificate, key }
    @State private var certificate: (name: String, text: String)?
    @State private var key: (name: String, text: String)?
    @State private var choosing: Part?
    @State private var problem: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text("Use Your Own Certificate").font(.headline)
            row("Certificate", certificate?.name, .certificate)
            row("Private key", key?.name, .key)
            Text("PEM files, the certificate with its full chain. They are sent to the server over SSH. A new certificate is used after you save the change and restart.")
                .settingsFooter()
            if let problem { Text(problem).font(.caption).foregroundStyle(.red) }
            HStack {
                Spacer()
                Button("Cancel", role: .cancel, action: cancel)
                Button("Upload") {
                    if let certificate, let key { upload(certificate.text + "\n" + key.text) }
                }
                .keyboardShortcut(.defaultAction)
                .disabled(certificate == nil || key == nil)
            }
        }
        .padding(20)
        .frame(minWidth: 340)
        .fileImporter(
            isPresented: Binding(get: { choosing != nil }, set: { if !$0 { choosing = nil } }),
            allowedContentTypes: [.data]
        ) { [choosing] result in
            guard let choosing else { return }
            read(result, as: choosing)
        }
    }

    private func row(_ title: String, _ name: String?, _ part: Part) -> some View {
        HStack {
            Text(title)
            Spacer()
            Text(name ?? "not chosen").foregroundStyle(.secondary).lineLimit(1)
            Button("Choose…") { choosing = part }
        }
    }

    private func read(_ result: Result<URL, Error>, as part: Part) {
        do {
            let url = try result.get()
            let scoped = url.startAccessingSecurityScopedResource()
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            let picked = (name: url.lastPathComponent, text: try String(contentsOf: url, encoding: .utf8))
            problem = nil
            if part == .certificate { certificate = picked } else { key = picked }
        } catch {
            problem = "The file could not be read: \(error.localizedDescription)"
        }
    }
}
