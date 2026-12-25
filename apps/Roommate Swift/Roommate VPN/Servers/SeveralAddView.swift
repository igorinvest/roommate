import SwiftUI

/// One user added to several servers at once. The manager adds them side by side and reports each
/// server on its own; a server that fails changes nothing on the others.
struct SeveralAddView: View {
    @EnvironmentObject private var manager: ServerManager
    @Environment(\.dismiss) private var dismiss

    @State private var name = ""
    @State private var chosen: Set<String> = []
    @State private var running = false
    @State private var outcomes: [String: AddResults.One] = [:]
    @State private var error: String?

    private var plan: String {
        let names = manager.servers.filter { chosen.contains($0.id) }.map(\.name)
        return names.isEmpty || name.isEmpty ? "Add" : "Add user \(name) on \(names.joined(separator: ", "))"
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Add a user to several servers").font(.headline)
            UserNameField(name: $name, hint: "Each server gets its own user and link.")
                .disabled(running || !outcomes.isEmpty)
            List {
                ForEach(manager.servers) { s in
                    HStack {
                        Toggle(s.name, isOn: Binding(
                            get: { chosen.contains(s.id) },
                            set: { if $0 { chosen.insert(s.id) } else { chosen.remove(s.id) } }
                        ))
                        .disabled(running || !outcomes.isEmpty)
                        Spacer()
                        outcomeView(s)
                    }
                }
            }
            .frame(minHeight: 160)
            if let error { Text(error).foregroundStyle(.red) }
            HStack {
                if running { ProgressView().controlSize(.small) }
                Spacer()
                if outcomes.isEmpty {
                    Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                    Button(plan) { Task { await run() } }
                        .keyboardShortcut(.defaultAction)
                        .disabled(chosen.isEmpty || name.isEmpty || running)
                } else {
                    Button("Done") { dismiss() }.keyboardShortcut(.defaultAction)
                }
            }
        }
        .padding(20)
        #if os(macOS)
        .frame(width: 520, height: 440)
        #endif
    }

    @ViewBuilder
    private func outcomeView(_ s: ServerInfo) -> some View {
        if let o = outcomes[s.id] {
            if o.ok {
                HStack {
                    Label("Added", systemImage: "checkmark.circle").foregroundStyle(Theme.on)
                    Button("Copy Link") { copyToClipboard(o.link) }
                }
            } else {
                Label(o.error, systemImage: "xmark.octagon").foregroundStyle(.red).lineLimit(2).help(o.error)
            }
        }
    }

    private func run() async {
        running = true
        error = nil
        defer { running = false }
        do {
            let r: AddResults = try await manager.send(["do": "users.add", "servers": Array(chosen), "name": name])
            for one in r.results { outcomes[one.server] = one }
        } catch {
            self.error = error.localizedDescription
        }
    }
}
