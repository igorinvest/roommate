import Foundation

/// Which sites a service uses, from the domain-list-community project on GitHub. All of its lists are one file,
/// fetched once and searched on this device, so GitHub does not learn what is looked for.
actor CommunityLists {
    static let shared = CommunityLists()
    nonisolated static let page = URL(string: "https://github.com/v2fly/domain-list-community")!
    nonisolated private static let file = URL(
        string: "https://github.com/v2fly/domain-list-community/releases/latest/download/dlc.dat_plain.yml")!

    nonisolated struct List: Identifiable, Hashable, Sendable {
        var id: String
        var sites: [String]
        /// "spotify" -> "Spotify"
        var name: String { id.prefix(1).uppercased() + id.dropFirst() }
    }

    /// Longer ones are collections, such as every site of a country, and too much for a server's list.
    nonisolated static let longest = 1000

    private var loading: Task<[List], Error>?

    /// The best matches first. A search with a dot in it looks for a site, others for a name.
    func search(_ text: String) async throws -> [List] {
        let lists = try await all()
        return Self.matches(text, in: lists)
    }

    private func all() async throws -> [List] {
        if let loading { return try await loading.value }
        let task = Task.detached {
            let (data, response) = try await URLSession.shared.data(from: Self.file)
            guard (response as? HTTPURLResponse)?.statusCode == 200 else { throw URLError(.badServerResponse) }
            let lists = Self.parse(String(decoding: data, as: UTF8.self))
            guard !lists.isEmpty else { throw URLError(.cannotParseResponse) }
            return lists
        }
        loading = task
        do {
            return try await task.value
        } catch {
            loading = nil  // the next search tries again
            throw error
        }
    }

    nonisolated static func matches(_ text: String, in lists: [List]) -> [List] {
        let wanted = text.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()
        func plain(_ s: String) -> String { s.filter { $0.isLetter || $0.isNumber } }
        let name = plain(wanted)
        guard name.count >= 2 else { return [] }
        let site = wanted.contains(".")
        let found = lists.compactMap { list -> (rank: Int, list: List)? in
            if site {
                return list.sites.contains { $0 == wanted || wanted.hasSuffix("." + $0) } ? (0, list) : nil
            }
            let id = plain(list.id)
            if id == name { return (0, list) }
            if id.hasPrefix(name) { return (1, list) }
            // ChatGPT is in the list "openai", as chatgpt.com.
            if list.sites.contains(where: { $0.hasPrefix(name + ".") }) { return (2, list) }
            return id.contains(name) ? (3, list) : nil
        }
        return found.sorted { ($0.rank, $0.list.sites.count, $0.list.id) < ($1.rank, $1.list.sites.count, $1.list.id) }
            .map(\.list)
    }

    /// The file has two kinds of lines that matter:
    ///   - name: "spotify"
    ///       - "domain:spotify.com:@tag"     (or full:, regexp:)
    nonisolated static func parse(_ text: String) -> [List] {
        var lists: [List] = []
        var id: String?
        var sites: Set<String> = []
        func finish() {
            guard let id else { return }
            // Subdomains are included, so a name below another one adds nothing.
            let needed = sites.filter { site in
                var rest = Substring(site)
                while let dot = rest.firstIndex(of: ".") {
                    rest = rest[rest.index(after: dot)...]
                    if sites.contains(String(rest)) { return false }
                }
                return true
            }
            if !needed.isEmpty && needed.count <= longest { lists.append(List(id: id, sites: needed.sorted())) }
        }
        for line in text.split(whereSeparator: \.isNewline) {
            let quoted = line.split(separator: "\"", omittingEmptySubsequences: false)
            guard quoted.count == 3 else { continue }
            if quoted[0] == "  - name: " {
                finish()
                id = String(quoted[1])
                sites = []
            } else if quoted[0].allSatisfy({ $0 == " " || $0 == "-" }) {
                let parts = quoted[1].split(separator: ":")
                if parts.count >= 2, parts[0] == "domain" || parts[0] == "full", isSite(parts[1]) {
                    sites.insert(parts[1].lowercased())
                }
            }
        }
        finish()
        return lists
    }

    /// What the server takes as a site; one it refuses would stop the whole list.
    nonisolated private static func isSite(_ s: Substring) -> Bool {
        let labels = s.split(separator: ".", omittingEmptySubsequences: false)
        return s.utf8.count <= 253 && labels.count >= 2 && labels.allSatisfy { l in
            !l.isEmpty && l.utf8.count <= 63 && l.first != "-" && l.last != "-"
                && l.allSatisfy { $0.isASCII && ($0.isLetter || $0.isNumber || $0 == "-") }
        } && !labels[labels.count - 1].allSatisfy(\.isNumber)
    }
}
