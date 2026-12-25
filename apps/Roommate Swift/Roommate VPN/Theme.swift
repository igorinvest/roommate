import SwiftUI

/// Roommate's own colours and shapes: the same in every macOS appearance, adjusted for dark mode.
enum Theme {
    /// The client colour (#219E78), the same as the logo files in docs/brand (tools/brand.py).
    static let on = Color(red: 0x21 / 255, green: 0x9E / 255, blue: 0x78 / 255)
    static let busy = Color(red: 0.93, green: 0.62, blue: 0.20)
    static let offTrack = Color.secondary.opacity(0.25)
    static let corner: CGFloat = 12
}

/// The one large switch in the middle of the window.
struct ConnectSwitch: View {
    var phase: TunnelController.Phase
    var action: () -> Void

    private var isOn: Bool { [.connected, .connecting, .reconnecting].contains(phase) }
    private var track: Color {
        switch phase {
        case .connected: return Theme.on
        case .connecting, .reconnecting, .disconnecting: return Theme.busy
        default: return Theme.offTrack
        }
    }

    var body: some View {
        Button(action: action) {
            ZStack(alignment: isOn ? .trailing : .leading) {
                Capsule().fill(track)
                Circle()
                    .fill(.white)
                    .shadow(color: .black.opacity(0.18), radius: 4, y: 2)
                    .padding(6)
                    .overlay {
                        if phase == .connecting || phase == .reconnecting || phase == .disconnecting {
                            ProgressView().controlSize(.small)
                        }
                    }
            }
            .frame(width: 132, height: 72)
            .animation(.spring(response: 0.3, dampingFraction: 0.75), value: phase)
        }
        .buttonStyle(.plain)
        // Not while disconnecting: a disabled button is dimmed, which changes the colour. The tap does nothing then.
        .disabled(phase == .loading || phase == .noProfile)
        .accessibilityLabel(isOn ? "Disconnect" : "Connect")
        .accessibilityValue(phase.words)
        .keyboardShortcut(.space, modifiers: [])
    }
}

/// The Roommate logo in the client colour: when connected, the house with its keyhole filled in
/// (a thin line around it); when not, an outline.
struct LogoMark: View {
    var connected: Bool
    var size: CGFloat

    var body: some View {
        ZStack {
            layer(connected ? "LogoConnected" : "LogoDisconnected").foregroundStyle(Theme.on)
        }
        .frame(width: size, height: size)
        .animation(.easeInOut(duration: 0.2), value: connected)
        .accessibilityHidden(true)
    }

    private func layer(_ name: String) -> some View {
        Image(name)
            .renderingMode(.template)
            .resizable()
            .interpolation(.high)
            .aspectRatio(contentMode: .fit)
    }
}
