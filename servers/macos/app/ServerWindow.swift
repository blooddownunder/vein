import ServiceManagement
import SwiftUI

struct ServerWindow: View {
    @EnvironmentObject private var share: Share
    @State private var managing = false
    @State private var pairing = false
    @State private var addresses = Net.addresses()
    @State private var atLogin = SMAppService.mainApp.status == .enabled

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Masthead(paused: pairing || managing, size: 58).frame(height: 142)
            VStack(alignment: .leading, spacing: 18) {
                HStack {
                    VStack(alignment: .leading, spacing: 3) {
                        Text("Share this Mac").font(.blood(20, .title3)).foregroundStyle(Blood.bone)
                        Text(share.line).font(.blood(13, .footnote)).foregroundStyle(share.status.connected ? Blood.hot : Blood.dim)
                    }
                    Spacer()
                    Toggle("Share this Mac", isOn: $share.on).labelsHidden().toggleStyle(.switch)
                        .disabled(!share.on && !share.canSee)
                }
                if share.on && share.status.running && !share.error.isEmpty {
                    Text(share.error).font(.blood(13)).foregroundStyle(Blood.hot).fixedSize(horizontal: false, vertical: true)
                }
                rule
                permission("See the screen", ok: share.canSee, why: "Screen recording, so that clients get a picture and sound.") {
                    if !CGRequestScreenCaptureAccess() { share.on = false; settings("Privacy_ScreenCapture") }
                }
                permission("Use the keyboard and mouse", ok: share.canType, why: "Accessibility, so that clients can type and click.") {
                    _ = AXIsProcessTrustedWithOptions([kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary)
                }
                rule
                row("Address") {
                    VStack(alignment: .trailing, spacing: 2) {
                        Text(addresses.first ?? "No network").font(.blood(15)).foregroundStyle(Blood.bone)
                            .lineLimit(1).minimumScaleFactor(0.75).textSelection(.enabled)
                        if addresses.count > 1 {
                            Text("Choose from \(addresses.count) addresses when pairing.").font(.blood(12)).foregroundStyle(Blood.dim)
                        }
                    }
                }
                row("Devices") {
                    HStack {
                        Button("Manage") { managing = true }.buttonStyle(PlainInkButton())
                        Button("Pair a device") { pairing = true }.buttonStyle(StampButton())
                            .disabled(!share.on || !share.status.allowed || share.status.connected || addresses.isEmpty)
                    }
                }
                row("Discoverable on this LAN") {
                    Toggle("Discoverable", isOn: $share.discoverable).labelsHidden().toggleStyle(.switch).controlSize(.small)
                }
                if share.discoveryIssue {
                    Text("Discovery failed. Check Local Network access or use the pairing link.")
                        .font(.blood(13)).foregroundStyle(Blood.hot).fixedSize(horizontal: false, vertical: true)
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
                HStack {
                    Text(share.status.connected ? "Disconnect all viewers before showing a new invitation." : "Invite each device separately. Use Vein on networks you trust.")
                        .foregroundStyle(Blood.dim).fixedSize(horizontal: false, vertical: true)
                    Spacer()
                    Link("Downloads and updates", destination: URL(string: "https://blooddownunder.dev/vein/#downloads")!)
                }.font(.blood(12, .caption))
            }
            .padding(20)
        }
        .frame(width: 460)
        .background(Blood.ground).tint(Blood.hot).preferredColorScheme(.dark)
        .sheet(isPresented: $pairing) { PairSheet(addresses: addresses).environmentObject(share) }
        .sheet(isPresented: $managing) { DeviceList() }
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
