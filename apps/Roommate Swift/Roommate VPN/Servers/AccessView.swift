import SwiftUI

/// The devices whose Roommate keys are on the server's login, one line each; removing one locks
/// that device out (a lost phone).
struct AccessView: View {
    @EnvironmentObject private var manager: ServerManager
    var server: ServerInfo

    @State private var access: Access?
    @State private var removing: Access.Key?

    var body: some View {
        VStack(spacing: 0) {
            if let access, access.limited {
                Text("This device's key on \(server.name) may run only roommated commands, so it cannot read the login's keys. Use a device with a full key, or the provider's console.")
                    .foregroundStyle(.secondary)
                    .multilineTextAlignment(.center)
                    .padding(30)
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            } else if let access {
                List {
                    Section("Devices running Roommate") {
                        if access.keys.isEmpty {
                            Text("None. This server uses a key file, not a device key.").foregroundStyle(.secondary)
                        }
                        ForEach(access.keys) { k in
                            HStack {
                                VStack(alignment: .leading, spacing: 2) {
                                    Text(k.device)
                                    Text(k.fingerprint + (k.limited ? " · roommated only" : ""))
                                        .font(.caption.monospaced())
                                        .foregroundStyle(.secondary)
                                }
                                Spacer()
                                if k.this_device {
                                    Text("this device").font(.caption).foregroundStyle(.secondary)
                                } else {
                                    Button("Remove…", role: .destructive) { removing = k }
                                }
                            }
                        }
                    }
                    Section {
                        Text("\(access.others) other keys are on this login; the app leaves them alone.")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                }
            } else {
                ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
            }
        }
        .task { await load() }
        .confirmationDialog("Remove this device's key?", isPresented: Binding(get: { removing != nil }, set: { if !$0 { removing = nil } })) {
            Button("Remove", role: .destructive) {
                if let k = removing { Task { await remove(k) } }
            }
        } message: {
            Text("That device can no longer manage \(server.name). Users and their links are not affected.")
        }
    }

    private func load() async {
        do {
            access = try await manager.send(["do": "access.list", "server": server.id])
        } catch {
            manager.lastError = error.localizedDescription
        }
    }

    private func remove(_ k: Access.Key) async {
        do {
            try await manager.run(["do": "access.remove", "server": server.id, "fingerprint": k.fingerprint])
            await load()
        } catch {
            manager.lastError = error.localizedDescription
        }
    }
}
