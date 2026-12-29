import CoreImage.CIFilterBuiltins
import SwiftUI

struct UsersView: View {
    @EnvironmentObject private var manager: ServerManager
    @EnvironmentObject private var tunnel: TunnelController
    var server: ServerInfo

    @State private var adding = false
    @State private var sharing: String?
    @State private var removing: String?
    @State private var working: String?
    @State private var connectingDevice = false

    private var users: [ServerStatus.User] { server.status?.users ?? [] }

    var body: some View {
        VStack(spacing: 0) {
            List {
                ForEach(users) { u in
                    HStack {
                        Circle()
                            .fill(u.connected > 0 ? Theme.on : Color.secondary.opacity(0.3))
                            .frame(width: 8, height: 8)
                            .help(u.connected > 0 ? "Connected now" : "Not connected")
                        VStack(alignment: .leading) {
                            Text(u.name).strikethrough(!u.enabled)
                            Text(u.enabled ? "\(byteWords(u.month.up + u.month.down)) this month" : "Paused")
                                .font(.caption)
                                .foregroundStyle(.secondary)
                        }
                        Spacer()
                        if working == u.name { ProgressView().controlSize(.small) }
                        Button("Share") { sharing = u.name }.disabled(!u.enabled)
                        Menu {
                            Button(u.enabled ? "Pause" : "Resume") {
                                Task { await change(u.name, u.enabled ? "users.pause" : "users.resume") }
                            }
                            Button("Remove…", role: .destructive) { removing = u.name }
                        } label: {
                            Image(systemName: "ellipsis")
                        }
                        .menuStyle(.borderlessButton)
                        .fixedSize()
                    }
                    .padding(.vertical, 2)
                }
            }
            .overlay {
                if users.isEmpty { Text("No users yet").foregroundStyle(.secondary) }
            }
            HStack {
                Button("Connect This Device…") { connectingDevice = true }
                    .help("Make a user for this device and use it here")
                Spacer()
                Button("Add User…") { adding = true }
            }
            .padding(12)
        }
        .sheet(isPresented: $adding) {
            AddUserView(server: server) { name in sharing = name }.environmentObject(manager)
        }
        .sheet(isPresented: $connectingDevice) {
            ConnectDeviceView(server: server).environmentObject(manager).environmentObject(tunnel)
        }
        .sheet(item: Binding(get: { sharing.map(Shared.init) }, set: { sharing = $0?.name })) { s in
            ShareView(server: server, name: s.name).environmentObject(manager)
        }
        .confirmationDialog("Remove \(removing ?? "") from \(server.name)?",
                            isPresented: Binding(get: { removing != nil }, set: { if !$0 { removing = nil } })) {
            Button("Remove", role: .destructive) {
                if let name = removing { Task { await change(name, "users.remove") } }
            }
        } message: {
            Text("They are disconnected now, and their link stops working. This cannot be undone; a new user gets a new link.")
        }
    }

    struct Shared: Identifiable {
        var name: String
        var id: String { name }
    }

    private func change(_ name: String, _ what: String) async {
        working = name
        defer { working = nil }
        do {
            let c: UserChange = try await manager.send(["do": what, "server": server.id, "name": name])
            if !c.warning.isEmpty { manager.lastError = c.warning }
        } catch {
            manager.lastError = error.localizedDescription
        }
    }
}

/// A user name field that says, as it is typed, whether the name works (the manager's rule).
struct UserNameField: View {
    @EnvironmentObject private var manager: ServerManager
    @Binding var name: String
    var hint: String

    var check: NameCheck? { try? manager.query(["do": "user_name.check", "name": name]) }

    var body: some View {
        TextField("Name", text: $name, prompt: Text("anna"))
        let c = check
        if name.isEmpty || c?.ok == true {
            Text(hint).font(.caption).foregroundStyle(.secondary)
        } else if let c {
            HStack {
                Text("Use \(c.rule).").font(.caption).foregroundStyle(.red)
                if !c.suggestion.isEmpty {
                    Button("Use “\(c.suggestion)”") { name = c.suggestion }.font(.caption)
                }
            }
        }
    }
}

// MARK: - Add

struct AddUserView: View {
    @EnvironmentObject private var manager: ServerManager
    @Environment(\.dismiss) private var dismiss
    var server: ServerInfo
    var added: (String) -> Void

    @State private var name = ""
    @State private var busy = false
    @State private var error: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Add a user to \(server.name)").font(.headline)
            UserNameField(name: $name, hint: "Each person or device gets its own user and link.")
            if let error { Text(error).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true) }
            HStack {
                if busy { ProgressView().controlSize(.small) }
                Spacer()
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Button(name.isEmpty ? "Add" : "Add \(name) on \(server.name)", action: add)
                    .keyboardShortcut(.defaultAction)
                    .disabled(name.isEmpty || busy)
            }
        }
        .padding(20)
        #if os(macOS)
        .frame(width: 420)
        #endif
    }

    private func add() {
        busy = true
        error = nil
        Task {
            defer { busy = false }
            do {
                let r: AddResults = try await manager.send(["do": "users.add", "servers": [server.id], "name": name])
                guard let one = r.results.first, one.ok else {
                    error = r.results.first?.error ?? "The user was not added."
                    return
                }
                if !one.warning.isEmpty { manager.lastError = one.warning }
                dismiss()
                added(name)
            } catch {
                self.error = error.localizedDescription
            }
        }
    }
}

// MARK: - Share

struct ShareView: View {
    @EnvironmentObject private var manager: ServerManager
    @Environment(\.dismiss) private var dismiss
    var server: ServerInfo
    var name: String

    @State private var profile: UserProfile?
    @State private var error: String?

    var body: some View {
        VStack(spacing: 14) {
            Text("\(name) on \(server.name)").font(.headline)
            if let p = profile {
                if let qr = qrImage(p.link) {
                    qr.interpolation(.none).resizable().frame(width: 220, height: 220)
                        .accessibilityLabel("QR code of the import link")
                }
                Text(p.link)
                    .font(.system(.caption2, design: .monospaced))
                    .textSelection(.enabled)
                    .lineLimit(3)
                    .truncationMode(.middle)
                Text("Send this link to \(name) only. Anyone with it can use the server as \(name).")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                HStack {
                    Button("Copy Link") { copyToClipboard(p.link) }
                    if let url = URL(string: p.link) {
                        ShareLink(item: url) { Text("Share…") }
                    }
                    Spacer()
                    Button("Done") { dismiss() }.keyboardShortcut(.defaultAction)
                }
            } else if let error {
                Text(error).foregroundStyle(.red)
                Button("Close") { dismiss() }
            } else {
                ProgressView()
            }
        }
        .padding(20)
        #if os(macOS)
        .frame(width: 400)
        #endif
        .task {
            do {
                profile = try await manager.send(["do": "users.link", "server": server.id, "name": name])
            } catch {
                self.error = error.localizedDescription
            }
        }
    }
}

func qrImage(_ text: String) -> Image? {
    let f = CIFilter.qrCodeGenerator()
    f.message = Data(text.utf8)
    f.correctionLevel = "M"
    guard let out = f.outputImage,
          let cg = CIContext().createCGImage(out, from: out.extent) else { return nil }
    #if os(macOS)
    return Image(nsImage: NSImage(cgImage: cg, size: NSSize(width: out.extent.width, height: out.extent.height)))
    #else
    return Image(uiImage: UIImage(cgImage: cg))
    #endif
}

// MARK: - Connect this device

/// A user for this device (the one there, or a new one) whose profile the client part of the app
/// then uses.
struct ConnectDeviceView: View {
    @EnvironmentObject private var manager: ServerManager
    @EnvironmentObject private var tunnel: TunnelController
    @Environment(\.dismiss) private var dismiss
    var server: ServerInfo

    @State private var name = ""
    @State private var busy = false
    @State private var error: String?

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Use \(server.name) on this device").font(.headline)
            UserNameField(name: $name, hint: "A user with this name is used if there is one, or added.")
            if tunnel.phase != .noProfile {
                Text("The app then uses this server together with the ones it has. A profile for this server is replaced.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            }
            if let error { Text(error).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true) }
            HStack {
                if busy { ProgressView().controlSize(.small) }
                Spacer()
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Button("Use on This Device", action: go)
                    .keyboardShortcut(.defaultAction)
                    .disabled(name.isEmpty || busy)
            }
        }
        .padding(20)
        #if os(macOS)
        .frame(width: 420)
        #endif
        .onAppear {
            if name.isEmpty, let n: SuggestedName = try? manager.query(["do": "device.suggested_name"]) { name = n.name }
        }
    }

    private func go() {
        busy = true
        error = nil
        Task {
            defer { busy = false }
            do {
                let c: Connected = try await manager.send(["do": "device.connect", "server": server.id, "name": name])
                await tunnel.importProfile(c.link)
                if let e = tunnel.lastError {
                    error = e
                    return
                }
                dismiss()
            } catch {
                self.error = error.localizedDescription
            }
        }
    }
}
