import SwiftUI
import UniformTypeIdentifiers
#if os(macOS)
import AppKit
#endif

/// Adding a server: where it is, which key, then its identity (host key) for the operator to accept.
struct AddServerView: View {
    @EnvironmentObject private var manager: ServerManager
    @Environment(\.dismiss) private var dismiss
    var added: (String) -> Void

    enum KeyWay: Hashable { case device, file }

    @State private var name = ""
    @State private var host = ""
    @State private var port = "22"
    @State private var login = "root"
    @State private var way: KeyWay = .device
    @State private var limited = false

    @State private var fileName = ""
    @State private var fileText = ""
    @State private var passphrase = ""
    @State private var choosingFile = false

    @State private var busy = false
    @State private var error: ManagerFailure?
    @State private var pending: PendingServer?

    private var deviceLine: KeyLine? { try? manager.query(["do": "device_key.line", "limited": limited]) }

    private var canConnect: Bool {
        !host.trimmingCharacters(in: .whitespaces).isEmpty && !busy && (way == .device || !fileText.isEmpty)
    }

    var body: some View {
        VStack(spacing: 0) {
            if let pending {
                trust(pending)
            } else {
                form
            }
        }
        #if os(macOS)
        .frame(width: 520)
        .frame(minHeight: 480)
        #endif
    }

    private var form: some View {
        VStack(spacing: 0) {
            Form {
                Section {
                    TextField("Name", text: $name, prompt: Text("Frankfurt"))
                    TextField("Address", text: $host, prompt: Text("203.0.113.5 or vpn.example.com"))
                        .autocorrectionDisabled()
                        #if os(iOS)
                        .textInputAutocapitalization(.never)
                        .keyboardType(.URL)
                        #endif
                    TextField("SSH port", text: $port)
                    TextField("Login", text: $login)
                        .autocorrectionDisabled()
                        #if os(iOS)
                        .textInputAutocapitalization(.never)
                        #endif
                } footer: {
                    Text("The app logs in with a key only, never a password.")
                }
                Section("Key") {
                    Picker("Key", selection: $way) {
                        Text("This device's key").tag(KeyWay.device)
                        Text("A key file").tag(KeyWay.file)
                    }
                    .pickerStyle(.segmented)
                    .labelsHidden()
                    if way == .device { deviceKeySection } else { fileKeySection }
                }
                if let error {
                    Section { Text(error.message).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true) }
                }
            }
            .formStyle(.grouped)
            buttons(primary: "Connect", enabled: canConnect, action: connect)
        }
        #if os(iOS)
        .fileImporter(isPresented: $choosingFile, allowedContentTypes: [.data, .plainText]) { result in
            if case .success(let url) = result { loadKeyFile(url) }
        }
        #endif
    }

    private func chooseKeyFile() {
        #if os(macOS)
        KeyFilePanel.choose { url in loadKeyFile(url) }
        #else
        choosingFile = true
        #endif
    }

    private func loadKeyFile(_ url: URL) {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        guard let text = try? String(contentsOf: url, encoding: .utf8) else {
            error = ManagerFailure(kind: "key", key: "", message: "The file could not be read.")
            return
        }
        fileName = url.lastPathComponent
        fileText = text
        error = nil
    }

    private var deviceKeySection: some View {
        Group {
            Text("Put this line into the server's ~/.ssh/authorized_keys, or paste it into your provider's “SSH keys” form when you create the server.")
                .font(.callout)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
            if let line = deviceLine {
                Text(line.line)
                    .font(.system(.caption, design: .monospaced))
                    .textSelection(.enabled)
                    .lineLimit(4)
                HStack {
                    Toggle("Only roommated commands", isOn: $limited)
                        .help("The key cannot open a shell. Use it with the root login.")
                    Spacer()
                    Button("Copy") { copyToClipboard(line.line) }
                }
            } else {
                Text("This device has no key for servers (the Keychain refused).").foregroundStyle(.red)
            }
            if limited {
                Text("With this line the key can run roommated and nothing else. The Access page then cannot list keys.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
            }
        }
    }

    private var fileKeySection: some View {
        Group {
            HStack {
                Text(fileText.isEmpty ? "No file chosen" : fileName)
                    .foregroundStyle(fileText.isEmpty ? .secondary : .primary)
                Spacer()
                Button("Choose Key File…", action: chooseKeyFile)
            }
            SecureField("Passphrase, if the file has one", text: $passphrase)
            Text("An OpenSSH or PEM private key. The app keeps a copy, and the passphrase, in the Keychain on this device.")
                .font(.caption)
                .foregroundStyle(.secondary)
                .fixedSize(horizontal: false, vertical: true)
        }
    }

    private func buttons(primary: String, enabled: Bool, action: @escaping () -> Void) -> some View {
        HStack {
            if busy { ProgressView().controlSize(.small) }
            Spacer()
            Button("Cancel") {
                if let pending { Task { await manager.perform(["do": "servers.cancel", "pending": pending.pending]) } }
                dismiss()
            }
            .keyboardShortcut(.cancelAction)
            Button(primary, action: action)
                .keyboardShortcut(.defaultAction)
                .disabled(!enabled)
        }
        .padding(14)
    }

    private func connect() {
        var request: [String: Any] = [
            "do": "servers.add", "name": name, "host": host, "port": Int(port) ?? 0, "user": login,
        ]
        request["key"] = way == .device
            ? ["kind": "device"]
            : ["kind": "file", "text": fileText, "passphrase": passphrase, "label": fileName]
        busy = true
        error = nil
        Task {
            defer { busy = false }
            do {
                pending = try await manager.send(request)
            } catch let e as ManagerFailure {
                error = e
            } catch {
                self.error = ManagerFailure(kind: "", key: "", message: error.localizedDescription)
            }
        }
    }

    // MARK: The server's identity

    private func trust(_ p: PendingServer) -> some View {
        VStack(spacing: 0) {
            Form {
                Section {
                    Text("Is this the server you created?")
                        .font(.headline)
                    Text("This is the server's identity. Your provider may show it in the server's console; or run on the server: ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                    Text(p.fingerprint)
                        .font(.system(.body, design: .monospaced))
                        .textSelection(.enabled)
                }
                Section {
                    Text("The app remembers it. If it ever changes, the app refuses to connect: the server was reinstalled, or someone is in between.")
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                }
                if busy {
                    Section { Text("Checking the login…").foregroundStyle(.secondary) }
                }
                if let error {
                    Section { Text(error.message).foregroundStyle(.red) }
                }
            }
            .formStyle(.grouped)
            buttons(primary: "Trust and Add", enabled: !busy) { accept(p) }
        }
    }

    private func accept(_ p: PendingServer) {
        busy = true
        error = nil
        Task {
            defer { busy = false }
            do {
                let server: ServerInfo = try await manager.send(["do": "servers.trust", "pending": p.pending])
                pending = nil
                dismiss()
                added(server.id)
            } catch let e as ManagerFailure {
                // The manager forgot the connection: back to the form, to connect again.
                pending = nil
                error = e
            } catch {
                self.error = ManagerFailure(kind: "", key: "", message: error.localizedDescription)
            }
        }
    }
}

#if os(macOS)
/// The open panel for a private key: starts in ~/.ssh and offers only files that can be one.
private final class KeyFilePanel: NSObject, NSOpenSavePanelDelegate {
    /// Shown as a sheet on the window the button is in, so cancelling returns focus there
    /// rather than letting AppKit bring another of the app's windows forward.
    static func choose(_ chosen: @escaping (URL) -> Void) {
        let panel = NSOpenPanel()
        panel.title = "Choose Key File"
        panel.message = "An OpenSSH or PEM private key, such as id_ed25519 or a .pem file."
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.directoryURL = sshFolder()
        let filter = KeyFilePanel()
        panel.delegate = filter
        let done: (NSApplication.ModalResponse) -> Void = { response in
            panel.delegate = nil
            withExtendedLifetime(filter) {}
            if response == .OK, let url = panel.url { chosen(url) }
        }
        if let window = NSApp.keyWindow {
            panel.beginSheetModal(for: window, completionHandler: done)
        } else {
            done(panel.runModal())
        }
    }

    /// Private keys have no extension (id_ed25519) or end in .pem or .key; the rest of ~/.ssh is not a key.
    static func mayBeKey(_ name: String) -> Bool {
        let lower = name.lowercased()
        let notKeys = ["known_hosts", "known_hosts.old", "config", "authorized_keys", "authorized_keys2", "environment", ".ds_store"]
        if notKeys.contains(lower) { return false }
        switch (lower as NSString).pathExtension {
        case "", "pem", "key": return true
        default: return false
        }
    }

    func panel(_ sender: Any, shouldEnable url: URL) -> Bool {
        if (try? url.resourceValues(forKeys: [.isDirectoryKey]).isDirectory) == true { return true }
        return Self.mayBeKey(url.lastPathComponent)
    }
}

/// The user's real ~/.ssh: inside the sandbox, NSHomeDirectory() is the app's container.
private func sshFolder() -> URL? {
    guard let entry = getpwuid(getuid()), let home = entry.pointee.pw_dir else { return nil }
    let folder = URL(fileURLWithPath: String(cString: home), isDirectory: true).appendingPathComponent(".ssh", isDirectory: true)
    var isFolder: ObjCBool = false
    guard FileManager.default.fileExists(atPath: folder.path, isDirectory: &isFolder), isFolder.boolValue else { return nil }
    return folder
}
#endif
