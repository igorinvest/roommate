import SwiftUI

struct ServerServicesView: View {
    @EnvironmentObject private var manager: ServerManager
    var server: ServerInfo

    @State private var catalog: Catalog?
    @State private var refresh: CatalogRefresh?
    @State private var busy = false
    @State private var adding = false

    /// The server sends everything through, so the list is not used.
    private var everything: Bool { server.status?.routing == "full" }

    var body: some View {
        VStack(spacing: 0) {
            if let c = catalog {
                if c.services.isEmpty {
                    Text(everything
                         ? "This server sends everything through, so it has no list of services."
                         : "Nothing goes through this server yet. Add a site or an app.")
                        .foregroundStyle(.secondary)
                        .frame(maxWidth: .infinity, maxHeight: .infinity)
                } else {
                    List(c.services) { s in
                        VStack(alignment: .leading, spacing: 2) {
                            HStack {
                                Text(s.name)
                                Spacer()
                                if let r = refresh?.services.first(where: { $0.id == s.id }) {
                                    Text(resultWords(r.result)).font(.caption)
                                        .foregroundStyle(r.result == "updated" ? Theme.on : Theme.busy)
                                }
                            }
                            Text(detail(s)).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                        }
                    }
                }
            } else {
                ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
            }
            HStack {
                Text("The catalog is a file on the server (routing.catalog). Address ranges are downloaded once a day.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Spacer()
                if busy { ProgressView().controlSize(.small) }
                Button("Refresh Ranges Now") { Task { await refreshRanges() } }.disabled(busy)
                if !everything {
                    Button("Add Site or App…") { adding = true }.disabled(busy || catalog == nil)
                }
            }
            .padding(12)
        }
        .task { await load() }
        .sheet(isPresented: $adding) {
            AddServiceView(server: server) { service in
                Task {
                    // Ranges of a network number come from a download; without it they would wait for the daily one.
                    if service.downloads { await refreshRanges() } else { await load() }
                }
            }
            .environmentObject(manager)
        }
    }

    private func detail(_ s: Catalog.Service) -> String {
        var parts = ["\(s.domains.count) domains"]
        if s.downloads { parts.append("\(s.ranges) address ranges") }
        if s.prefixes > 0 { parts.append("\(s.prefixes) fixed ranges") }
        if s.updated > 0 {
            parts.append("updated " + Date(timeIntervalSince1970: TimeInterval(s.updated)).formatted(date: .abbreviated, time: .omitted))
        }
        return parts.joined(separator: " · ")
    }

    private func resultWords(_ r: String) -> String {
        switch r {
        case "updated": return "updated"
        case "failed": return "download failed"
        case "too_many": return "too many ranges"
        case "held_back": return "held back (shrank too much)"
        default: return r
        }
    }

    private func load() async {
        do {
            catalog = try await manager.send(["do": "catalog.list", "server": server.id])
        } catch {
            manager.lastError = error.localizedDescription
        }
    }

    private func refreshRanges() async {
        busy = true
        defer { busy = false }
        do {
            refresh = try await manager.send(["do": "catalog.refresh", "server": server.id])
            await load()
        } catch {
            manager.lastError = error.localizedDescription
        }
    }
}

// MARK: - Add

/// A new entry for the server's list. The server checks what is typed and says what is wrong with it.
struct AddServiceView: View {
    @EnvironmentObject private var manager: ServerManager
    @Environment(\.dismiss) private var dismiss
    var server: ServerInfo
    var added: (Catalog.Service) -> Void

    @State private var name = ""
    @State private var addresses = ""
    @State private var busy = false
    @State private var error: String?

    private var ready: Bool {
        ![name, addresses].contains { $0.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty }
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Add a site or app to \(server.name)").font(.headline)
            CommunitySearch { list in
                name = list.name
                addresses = list.sites.joined(separator: ", ")
                error = nil
            }
            TextField("Name", text: $name, prompt: Text("Wikipedia"))
            TextField("Sites", text: $addresses, prompt: Text("wikipedia.org, wikimedia.org"), axis: .vertical)
                .lineLimit(3...8)
                .autocorrectionDisabled()
                #if os(iOS)
                .textInputAutocapitalization(.never)
                .keyboardType(.URL)
                #endif
            Text("Every site it uses, separated by commas. Subdomains are included. For an app that connects to addresses directly, add its IPv4 ranges (203.0.113.0/24) or network number (AS64500) too.")
                .settingsFooter()
            Text("Connected devices get it at once. People who chose their services themselves turn it on in their app.")
                .settingsFooter()
            if let error { Text(error).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true) }
            HStack {
                if busy { ProgressView().controlSize(.small) }
                Spacer()
                Button("Cancel") { dismiss() }.keyboardShortcut(.cancelAction)
                Button("Add", action: add).keyboardShortcut(.defaultAction).disabled(!ready || busy)
            }
        }
        .textFieldStyle(.roundedBorder)
        .padding(20)
        #if os(macOS)
        .frame(width: 440)
        #endif
    }

    private func add() {
        busy = true
        error = nil
        Task {
            defer { busy = false }
            do {
                let r: ServiceAdded = try await manager.send(
                    ["do": "catalog.add", "server": server.id, "name": name, "value": addresses])
                if !r.warning.isEmpty { manager.lastError = r.warning }
                dismiss()
                added(r.service)
            } catch {
                self.error = error.localizedDescription
            }
        }
    }
}

/// Finds a service in the community's lists, to fill in the form.
struct CommunitySearch: View {
    var pick: (CommunityLists.List) -> Void

    @State private var text = ""
    @State private var found: [CommunityLists.List]?
    @State private var searching = false
    @State private var problem: String?

    private static let most = 30

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            TextField("Search", text: $text, prompt: Text("Search known sites and apps, such as Spotify"))
                .autocorrectionDisabled()
                #if os(iOS)
                .textInputAutocapitalization(.never)
                #endif
            if searching { ProgressView().controlSize(.small) }
            if let problem { Text(problem).font(.caption).foregroundStyle(.red) }
            if let found {
                if found.isEmpty {
                    Text("Nothing found. Enter its sites below.").settingsFooter()
                } else {
                    ScrollView {
                        LazyVStack(alignment: .leading, spacing: 0) {
                            ForEach(found.prefix(Self.most)) { list in
                                Button {
                                    pick(list)
                                    text = ""
                                } label: {
                                    HStack {
                                        Text(list.name)
                                        Spacer()
                                        Text(list.sites.count == 1 ? "1 site" : "\(list.sites.count) sites")
                                            .font(.caption).foregroundStyle(.secondary)
                                    }
                                    .padding(.vertical, 4)
                                    .contentShape(Rectangle())
                                }
                                .buttonStyle(.plain)
                            }
                        }
                    }
                    .frame(height: min(CGFloat(found.count) * 26, 150))
                }
            }
            Text("Searching downloads the lists of [domain-list-community](\(CommunityLists.page.absoluteString)) from GitHub. Check what it fills in before you add it.")
                .settingsFooter()
        }
        .task(id: text) { await search() }
    }

    private func search() async {
        problem = nil
        guard text.trimmingCharacters(in: .whitespaces).count >= 2 else {
            found = nil
            searching = false
            return
        }
        // Waits for a pause in typing; another letter cancels this one.
        try? await Task.sleep(nanoseconds: 250_000_000)
        guard !Task.isCancelled else { return }
        searching = true
        do {
            let lists = try await CommunityLists.shared.search(text)
            guard !Task.isCancelled else { return }
            found = lists
        } catch {
            guard !Task.isCancelled else { return }
            found = nil
            problem = "The lists could not be downloaded: \(error.localizedDescription)"
        }
        searching = false
    }
}
