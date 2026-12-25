import SwiftUI

struct ServerServicesView: View {
    @EnvironmentObject private var manager: ServerManager
    var server: ServerInfo

    @State private var catalog: Catalog?
    @State private var refresh: CatalogRefresh?
    @State private var busy = false

    var body: some View {
        VStack(spacing: 0) {
            if let c = catalog {
                if c.services.isEmpty {
                    Text(server.status?.routing == "full"
                         ? "This server sends everything through, so it has no list of services."
                         : "The catalog is empty.")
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
            }
            .padding(12)
        }
        .task { await load() }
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
