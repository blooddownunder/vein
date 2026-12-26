import SwiftUI

// The parts of the look that show a connection or a session.

struct ConnectionRow: View {
    let connection: Connection
    var body: some View {
        let ready = KeyStore.get(connection.id) != nil
        HStack(spacing: 14) {
            DropGauge(level: ready ? 1 : 0).frame(height: 30)
            VStack(alignment: .leading, spacing: 3) {
                Text(connection.name.isEmpty ? connection.host : connection.name).font(.blood(20, .title3)).foregroundStyle(Blood.bone)
                Text(connection.address).font(.blood(13, .footnote)).foregroundStyle(Blood.dim)
            }
            .lineLimit(1)
            Spacer(minLength: 8)
            Stamp(text: ready ? "Connect" : "Needs a key", quiet: !ready, seed: Double(connection.port % 97)).layoutPriority(1)
        }
    }
}

/// Everything between "tap" and the first picture, and what went wrong if there is none.
struct SessionStatus: View {
    @ObservedObject var session: RemoteSession
    let noAnswer: String
    let leave: () -> Void

    private var lost: Bool { session.phase == .lost || session.phase == .failed }

    var body: some View {
        GeometryReader { g in
            let flat = g.size.height < 480, drop = min(210, g.size.height * (flat ? 0.5 : 0.32))
            let row = flat ? AnyLayout(HStackLayout(spacing: 20)) : AnyLayout(VStackLayout(spacing: 6))
            row {
                VStack(spacing: 0) {
                    Vial(level: level, beating: !lost && session.phase != .noKey).frame(width: drop, height: drop)
                        .animation(.smooth(duration: 0.5), value: level)
                    HeartMonitor(beating: !lost && session.phase != .noKey).frame(width: min(g.size.width, 420) * (flat ? 0.7 : 1), height: 60)
                }
                VStack(spacing: 12) { words }.frame(maxWidth: 340)
            }
            .frame(maxWidth: .infinity, maxHeight: .infinity)
        }
        .padding()
        .background { Tide(veins: false) }
        .environment(\.colorScheme, .dark)
    }

    private var level: Double {
        switch session.phase {
        case .connecting: 0.45
        case .connected: 0.85
        default: 0
        }
    }

    private func title(_ s: String) -> some View { Text(s).font(.brand(38, .title)).foregroundStyle(Blood.bone).inked(0.8).accessibilityAddTraits(.isHeader) }
    private func text(_ s: String) -> some View {
        Text(s).font(.blood(15, .subheadline)).foregroundStyle(Blood.dim).multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true)
    }

    @ViewBuilder private var words: some View {
        switch session.phase {
        case .connecting:
            title("FINDING A VEIN")
            text("Connecting to \(session.connection.address)")
            Button("Cancel", action: leave).buttonStyle(PlainInkButton())
        case .connected:
            title("GOT A PULSE")
            text("Waking the display…")
        case .noKey:
            title("NO KEY")
            text("Edit this connection and add its key.")
            Button("Close", action: leave).buttonStyle(PlainInkButton())
        default:
            title(session.phase == .lost ? "FLATLINED" : "NO PULSE")
            text(session.phase == .lost ? "Connection lost. The network dropped, or another device connected." : "No answer. " + noAnswer)
            HStack(spacing: 14) {
                Button("Close", action: leave).buttonStyle(PlainInkButton())
                Button("Reconnect") { session.open() }.buttonStyle(StampButton()).keyboardShortcut(.defaultAction)
            }
            .padding(.top, 6)
        }
    }
}

/// Covers the session until the first picture, then bursts open.
struct SessionCover: View {
    @ObservedObject var session: RemoteSession
    let noAnswer: String
    let leave: () -> Void
    @Environment(\.accessibilityReduceMotion) private var still
    @State private var opening = 0.0
    @State private var gone = false

    private var ready: Bool { session.phase == .connected && session.hasPicture }

    var body: some View {
        ZStack {
            if !ready { SessionStatus(session: session, noAnswer: noAnswer, leave: leave) }
            else if !gone { Burst(at: opening).allowsHitTesting(false).accessibilityHidden(true) }
        }
        .onChange(of: ready, initial: true) { _, now in
            (opening, gone) = (0, still)
            guard now, !still else { return }
            withAnimation(.easeIn(duration: 0.6)) { opening = 1 } completion: { gone = true }
        }
    }
}
