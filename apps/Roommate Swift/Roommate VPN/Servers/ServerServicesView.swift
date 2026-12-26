import SwiftUI

struct ServerServicesView: View {
    @EnvironmentObject private var manager: ServerManager
    var server: ServerInfo

    @State private var catalog: Catalog?
    @State private var refresh: CatalogRefresh?
    @State private var busy = false
    @State private var adding = false
    @State private var shown: Catalog.Service?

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
                        Button { shown = s } label: { row(s) }
                            .buttonStyle(.plain)
                            .accessibilityHint("Shows its sites")
                    }
                }
            } else {
                ProgressView().frame(maxWidth: .infinity, maxHeight: .infinity)
            }
            HStack {
                Text("The catalog is a file on the server (routing.catalog). Address ranges and community lists are updated once a day.")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Spacer()
                if busy { ProgressView().controlSize(.small) }
                Button("Refresh Now") { Task { await refreshRanges() } }.disabled(busy)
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
        .sheet(item: $shown) { service in
            ServiceView(server: server, service: service) { Task { await load() } }
                .environmentObject(manager)
        }
    }

    private func row(_ s: Catalog.Service) -> some View {
        HStack {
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
            Image(systemName: "chevron.right").font(.caption).foregroundStyle(.tertiary).accessibilityHidden(true)
        }
        .contentShape(Rectangle())
    }

    private func detail(_ s: Catalog.Service) -> String {
        var parts = [s.domains.count == 1 ? "1 site" : "\(s.domains.count) sites"]
        if !s.list.isEmpty { parts.append("kept up to date") }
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
        case "too_many": return "too many ranges or sites"
        case "held_back": return "held back (changed too much)"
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
    /// The list that was picked in the search.
    @State private var picked: CommunityLists.List?
    /// The server keeps the sites as they are in that list.
    @State private var follow = false
    @State private var busy = false
    @State private var error: String?

    /// Commas and spaces work too, for a pasted list.
    private var entries: [String] {
        addresses.split { $0.isWhitespace || $0 == "," || $0 == ";" }.map(String.init)
    }

    private var ready: Bool {
        !name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty && !entries.isEmpty
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("Add a site or app to \(server.name)").font(.headline)
            CommunitySearch { list in
                name = list.name
                picked = list
                follow = true
                addresses = list.sites.joined(separator: "\n")
                error = nil
            }
            TextField("Name", text: $name, prompt: Text("Wikipedia"))
            if let picked {
                Toggle("Keep up to date from the community list", isOn: $follow)
                    .onChange(of: follow) { on in
                        if on { addresses = picked.sites.joined(separator: "\n") }
                    }
            }
            if follow {
                SitesText(text: addresses)
                Text("The server updates these sites once a day. To change them yourself, turn this off.")
                    .settingsFooter()
            } else {
                SitesEditor(text: $addresses)
                Text("Every site it uses, one per line. Subdomains are included. For an app that connects to addresses directly, add its IPv4 ranges (203.0.113.0/24) or network number (AS64500) too.")
                    .settingsFooter()
            }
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
                    ["do": "catalog.add", "server": server.id, "name": name, "value": entries.joined(separator: ", "),
                     "list": follow ? picked?.id ?? "" : ""])
                if !r.warning.isEmpty { manager.lastError = r.warning }
                dismiss()
                added(r.service)
            } catch {
                self.error = error.localizedDescription
            }
        }
    }
}

/// A list of sites, one per line. It keeps its height and scrolls, so a long list can be read and edited.
struct SitesEditor: View {
    @Binding var text: String

    var body: some View {
        TextEditor(text: $text)
            .font(.body)
            .autocorrectionDisabled()
            #if os(iOS)
            .textInputAutocapitalization(.never)
            .keyboardType(.URL)
            #endif
            .scrollContentBackground(.hidden)
            .overlay(alignment: .topLeading) {
                if text.isEmpty {
                    Text(verbatim: "wikipedia.org\nwikimedia.org")
                        .foregroundStyle(.tertiary)
                        #if os(iOS)
                        .padding(.top, 8)
                        #endif
                        .padding(.leading, 5)
                        .allowsHitTesting(false)
                        .accessibilityHidden(true)
                }
            }
            .padding(.vertical, 6)
            .padding(.horizontal, 3)
            .frame(height: 170)
            .background(.background, in: RoundedRectangle(cornerRadius: 6))
            .overlay(RoundedRectangle(cornerRadius: 6).strokeBorder(.quaternary))
            .accessibilityLabel("Sites")
    }
}

/// The same list when it cannot be changed. Only the lines in sight are laid out: a list can have thousands.
struct SitesText: View {
    var text: String

    var body: some View {
        ScrollView {
            let lines = text.split(separator: "\n")
            LazyVStack(alignment: .leading, spacing: 0) {
                ForEach(lines.indices, id: \.self) { Text(verbatim: String(lines[$0])) }
            }
            .textSelection(.enabled)
            .foregroundStyle(.secondary)
            .padding(.vertical, 6)
            .padding(.horizontal, 8)
        }
        .frame(height: 170)
        .overlay(RoundedRectangle(cornerRadius: 6).strokeBorder(.quaternary))
        .accessibilityLabel("Sites")
    }
}

// MARK: - View and delete

/// What a service consists of. It is not edited: to change one, copy its sites, delete it and add it again.
struct ServiceView: View {
    @EnvironmentObject private var manager: ServerManager
    @Environment(\.dismiss) private var dismiss
    var server: ServerInfo
    var service: Catalog.Service
    var deleted: () -> Void

    @State private var confirming = false
    @State private var busy = false
    @State private var copied = false
    @State private var error: String?

    private var sites: String { (service.domains + service.addresses).joined(separator: "\n") }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(service.name).font(.headline)
            SitesText(text: sites)
            Text(service.list.isEmpty
                 ? "These sites do not change by themselves. To change them, copy them, delete the service and add it again."
                 : "The server updates these sites once a day from the community list “\(service.list)”.")
                .settingsFooter()
            if let error { Text(error).foregroundStyle(.red).fixedSize(horizontal: false, vertical: true) }
            HStack {
                Button("Delete…", role: .destructive) { confirming = true }.disabled(busy)
                Button(copied ? "Copied" : "Copy Sites") {
                    copyToClipboard(sites)
                    copied = true
                }
                if busy { ProgressView().controlSize(.small) }
                Spacer()
                Button("Done") { dismiss() }.keyboardShortcut(.defaultAction)
            }
        }
        .padding(20)
        #if os(macOS)
        .frame(width: 440)
        #endif
        .confirmationDialog("Delete \(service.name) from \(server.name)?", isPresented: $confirming) {
            Button("Delete", role: .destructive, action: delete)
        } message: {
            Text("Connected devices stop sending it through this server at once.")
        }
    }

    private func delete() {
        busy = true
        error = nil
        Task {
            defer { busy = false }
            do {
                let r: ServiceRemoved = try await manager.send(
                    ["do": "catalog.remove", "server": server.id, "service": service.id])
                if !r.warning.isEmpty { manager.lastError = r.warning }
                dismiss()
                deleted()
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
