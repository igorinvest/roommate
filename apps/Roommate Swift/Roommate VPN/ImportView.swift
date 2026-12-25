import SwiftUI
import UniformTypeIdentifiers

/// The first start: bring in the profile the server's owner sent you.
struct ImportView: View {
    @EnvironmentObject private var tunnel: TunnelController
    @EnvironmentObject private var servers: ServerManager
    #if os(macOS)
    @Environment(\.openWindow) private var openWindow
    #else
    @State private var showingServers = false
    #endif
    @State private var link = ""
    @State private var choosingFile = false

    var body: some View {
        VStack(spacing: 14) {
            LogoMark(connected: false, size: 64)
            Text("Add your profile")
                .font(.system(size: 20, weight: .semibold, design: .rounded))
            Text("Paste the import link you were sent, or open the profile file.")
                .font(.callout)
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
            TextField("roommate://import/…", text: $link)
                .textFieldStyle(.roundedBorder)
                .onSubmit(importLink)
            HStack {
                Button("Open File…") { choosingFile = true }
                Spacer()
                Button("Add", action: importLink)
                    .keyboardShortcut(.defaultAction)
                    .disabled(link.trimmingCharacters(in: .whitespaces).isEmpty)
            }
            Button(servers.isOperator ? "Your Servers…" : "I run my own server") {
                #if os(macOS)
                openWindow(id: "servers")
                #else
                showingServers = true
                #endif
            }
            #if os(macOS)
            .buttonStyle(.link)
            #else
            .buttonStyle(.borderless)
            #endif
            .font(.callout)
            .padding(.top, 6)
        }
        .padding(.horizontal, 28)
        #if os(iOS)
        .fullScreenCover(isPresented: $showingServers) {
            NavigationStack {
                ServersView()
                    .toolbar {
                        ToolbarItem(placement: .cancellationAction) { Button("Close") { showingServers = false } }
                    }
            }
            .environmentObject(servers)
            .environmentObject(tunnel)
        }
        #endif
        .fileImporter(isPresented: $choosingFile, allowedContentTypes: Self.types) { result in
            guard case .success(let url) = result else { return }
            let scoped = url.startAccessingSecurityScopedResource()
            defer { if scoped { url.stopAccessingSecurityScopedResource() } }
            guard let text = try? String(contentsOf: url, encoding: .utf8) else {
                tunnel.lastError = "The file could not be read."
                return
            }
            Task { await tunnel.importProfile(text) }
        }
    }

    private func importLink() {
        let text = link
        Task {
            await tunnel.importProfile(text)
            if tunnel.lastError == nil { link = "" }
        }
    }

    static var types: [UTType] {
        [UTType(filenameExtension: "toml"), .plainText, .data].compactMap { $0 }
    }
}
