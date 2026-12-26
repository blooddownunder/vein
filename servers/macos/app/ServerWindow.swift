import ServiceManagement
import SwiftUI

struct ServerWindow: View {
    @EnvironmentObject private var share: Share
    @Environment(\.controlActiveState) private var active
    @State private var copied = false
    @State private var pairing = false
    @State private var addresses = Net.addresses()
    @State private var atLogin = SMAppService.mainApp.status == .enabled

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Masthead(paused: active == .inactive, size: 64).frame(height: 220)
            VStack(alignment: .leading, spacing: 18) {
                HStack {
                    VStack(alignment: .leading, spacing: 3) {
                        Text("Share this Mac").font(.blood(20, .title3)).foregroundStyle(Blood.bone)
                        Text(share.line).font(.blood(13, .footnote)).foregroundStyle(share.status.connected ? Blood.hot : Blood.dim)
                    }
                    Spacer()
                    Toggle("Share this Mac", isOn: $share.on).labelsHidden().toggleStyle(.switch)
                }
                rule
                permission("See the screen", ok: share.canSee, why: "Screen recording, so that clients get a picture and sound.") {
                    if !CGRequestScreenCaptureAccess() { settings("Privacy_ScreenCapture") }
                }
                permission("Use the keyboard and mouse", ok: share.canType, why: "Accessibility, so that clients can type and click.") {
                    _ = AXIsProcessTrustedWithOptions([kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary)
                }
                rule
                row("Address") {
                    Text(addresses.isEmpty ? "No network" : addresses.joined(separator: "\n")).font(.blood(16)).foregroundStyle(Blood.bone).multilineTextAlignment(.trailing).textSelection(.enabled)
                }
                row("iPhone") {
                    Button("Show code") { pairing = true }.buttonStyle(PlainInkButton()).disabled(!share.on || share.status.connected)
                }
                row("Key") {
                    // The key stays off the screen: this screen may be shared.
                    Button(copied ? "Copied" : "Copy key") {
                        let b = NSPasteboard.general, t = NSPasteboard.PasteboardType("org.nspasteboard.ConcealedType")
                        b.clearContents()
                        b.setString(ServerKey.hex(share.key), forType: .string)
                        b.setString("", forType: t)
                        copied = true
                        DispatchQueue.main.asyncAfter(deadline: .now() + 2) { copied = false }
                    }
                    .buttonStyle(PlainInkButton())
                }
                if NSScreen.screens.count > 1 {
                    row("Screen") {
                        Picker("Screen", selection: $share.display) {
                            Text("Main screen").tag(UInt32(0))
                            ForEach(NSScreen.screens, id: \.self) { s in Text(s.localizedName).tag(s.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? UInt32 ?? 0) }
                        }
                        .labelsHidden().fixedSize()
                    }
                }
                row("Open at login") {
                    Toggle("Open at login", isOn: $atLogin).labelsHidden().toggleStyle(.switch).controlSize(.small)
                        .onChange(of: atLogin) { _, on in
                            do { if on { try SMAppService.mainApp.register() } else { try SMAppService.mainApp.unregister() } } catch { atLogin = SMAppService.mainApp.status == .enabled }
                        }
                }
                Text("Anyone with the key can see and control this Mac. Use Vein on networks you trust.")
                    .font(.blood(12, .caption)).foregroundStyle(Blood.dim).fixedSize(horizontal: false, vertical: true)
            }
            .padding(20)
        }
        .frame(width: 460)
        .background(Blood.ground).tint(Blood.hot).preferredColorScheme(.dark)
        .sheet(isPresented: $pairing) { PairSheet(addresses: addresses).environmentObject(share) }
        .onAppear {
            #if DEBUG
            if ProcessInfo.processInfo.environment["VEIN_PAIR"] != nil { pairing = true }
            Look.take()
            #endif
        }
        .onReceive(Timer.publish(every: 5, on: .main, in: .common).autoconnect()) { _ in addresses = Net.addresses() }
    }

    private var rule: some View { Rectangle().fill(Blood.rule).frame(height: 1) }

    private func row<V: View>(_ name: String, @ViewBuilder _ v: () -> V) -> some View {
        HStack(alignment: .firstTextBaseline) { Text(name).font(.blood(16)).foregroundStyle(Blood.dim); Spacer(); v() }
    }

    private func permission(_ name: String, ok: Bool, why: String, ask: @escaping () -> Void) -> some View {
        HStack(spacing: 14) {
            DropGauge(level: ok ? 1 : 0).frame(height: 26)
            VStack(alignment: .leading, spacing: 3) {
                Text(name).font(.blood(16)).foregroundStyle(Blood.bone)
                if !ok { Text(why).font(.blood(12, .caption)).foregroundStyle(Blood.dim).fixedSize(horizontal: false, vertical: true) }
            }
            Spacer(minLength: 8)
            if ok { Stamp(text: "Allowed", quiet: true) } else { Button("Allow", action: ask).buttonStyle(StampButton()) }
        }
    }

    private func settings(_ pane: String) {
        if let u = URL(string: "x-apple.systempreferences:com.apple.preference.security?" + pane) { NSWorkspace.shared.open(u) }
    }
}

enum Net {
    /// The addresses that other devices on the network can use.
    static func addresses() -> [String] {
        var list: UnsafeMutablePointer<ifaddrs>?, out: [String] = []
        guard getifaddrs(&list) == 0 else { return [] }
        defer { freeifaddrs(list) }
        for p in sequence(first: list, next: { $0?.pointee.ifa_next }) {
            guard let i = p?.pointee, let a = i.ifa_addr, a.pointee.sa_family == UInt8(AF_INET), i.ifa_flags & UInt32(IFF_LOOPBACK) == 0, i.ifa_flags & UInt32(IFF_UP) != 0 else { continue }
            var name = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            if getnameinfo(a, socklen_t(a.pointee.sa_len), &name, socklen_t(name.count), nil, 0, NI_NUMERICHOST) == 0 {
                let s = String(cString: name)
                if !s.hasPrefix("169.254."), !out.contains(s) { out.append(s) }
            }
        }
        return out
    }
}
