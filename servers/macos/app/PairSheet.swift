import CoreImage.CIFilterBuiltins
import SwiftUI

/// A different, short-lived invitation for each device.
struct PairSheet: View {
    @EnvironmentObject private var share: Share
    @Environment(\.dismiss) private var dismiss
    let addresses: [String]
    @State private var address = ""
    @State private var label = ""
    @State private var control = true
    @State private var link = ""
    @State private var pending: UInt64 = 0
    @State private var failed = false
    @State private var copied = false
    @State private var copyFailed = false
    @State private var until = Date()

    var body: some View {
        VStack(spacing: 16) {
            Text("Pair a device").font(.blood(20, .title3)).foregroundStyle(Blood.bone)
            if !link.isEmpty, let code = Self.code(link) {
                Image(decorative: code, scale: 1).interpolation(.none).resizable().frame(width: 260, height: 260)
                    .padding(20).background(.white)
                    .accessibilityElement().accessibilityLabel("Single-use Vein invitation")
                Text("\(label) · \(control ? "Remote control" : "View only")").lineLimit(2)
                Text("\(address) · UDP \(String(Share.port))").font(.blood(13)).textSelection(.enabled)
                Text("Scan with Camera or paste the link into Vein. Connect within five minutes. Keep this invitation private.")
                    .font(.blood(13)).foregroundStyle(Blood.dim).multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true)
                Text(until, style: .timer).monospacedDigit()
                Button(copied ? "Copied" : "Copy invitation", action: copyLink).buttonStyle(PlainInkButton())
                if copyFailed { Text("Couldn’t copy privately. Scan the code instead.").foregroundStyle(Blood.hot) }
            } else if addresses.isEmpty {
                Text("This Mac is not on a network.").font(.blood(16)).foregroundStyle(Blood.dim)
            } else {
                TextField("Person and device, e.g. Jo’s laptop", text: $label)
                Picker("Access", selection: $control) {
                    Text("View only").tag(false)
                    Text("Remote control").tag(true)
                }.pickerStyle(.segmented)
                if addresses.count > 1 {
                    Picker("Address", selection: $address) { ForEach(addresses, id: \.self) { Text($0).tag($0) } }
                    Text("UDP \(String(Share.port))").font(.blood(13))
                } else {
                    Text("Address: \(addresses[0]) · UDP \(String(Share.port))").font(.blood(13))
                }
                if failed { Text("Can’t create an invitation. Check the label and the 32-device limit.").foregroundStyle(Blood.hot) }
                Button("Create invitation") { create() }.buttonStyle(StampButton())
                    .disabled(!addresses.contains(address) || label.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || label.utf8.count > 63)
            }
            Button("Done") { dismiss() }.buttonStyle(PlainInkButton()).keyboardShortcut(.cancelAction)
        }
        .padding(24).frame(width: 400)
        .background(Blood.ground).tint(Blood.hot).preferredColorScheme(.dark)
        .onAppear { address = addresses.first ?? "" }
        .onChange(of: addresses) { _, available in
            if !available.contains(address) { hide(); address = available.first ?? "" }
        }
        .onReceive(Timer.publish(every: 1, on: .main, in: .common).autoconnect()) { now in
            if !link.isEmpty && (now >= until || mac_pending(pending) == 0) { hide() }
        }
        .onChange(of: share.status.connected) { _, on in if on { hide(); dismiss() } }
        .onChange(of: share.status.allowed) { _, allowed in if !allowed { hide(); dismiss() } }
        .onChange(of: share.on) { _, on in if !on { hide(); dismiss() } }
    }

    private func hide() {
        link = ""
        pending = 0
        copied = false
        copyFailed = false
    }

    private func copyLink() {
        guard share.on, !link.isEmpty, mac_pending(pending) != 0 else { hide(); return }
        let item = NSPasteboardItem()
        guard item.setString("", forType: .init("org.nspasteboard.ConcealedType")),
              item.setString("", forType: .init("org.nspasteboard.TransientType")),
              item.setString(link, forType: .string) else { copyFailed = true; return }
        let b = NSPasteboard.general
        b.prepareForNewContents(with: .currentHostOnly)
        copied = b.writeObjects([item])
        copyFailed = !copied
    }

    private func create() {
        var token = [CChar](repeating: 0, count: 65)
        guard share.on, share.status.allowed, !share.status.connected, addresses.contains(address) else { failed = true; return }
        pending = mac_invite(label.trimmingCharacters(in: .whitespacesAndNewlines), control, &token)
        let expiry = mac_pending(pending)
        guard expiry != 0 else { failed = true; return }
        until = Date(timeIntervalSince1970: TimeInterval(expiry))
        link = Net.invitation(address: address, port: Share.port, name: Host.current().localizedName ?? "Mac",
                              token: String(cString: token), control: control) ?? ""
        failed = link.isEmpty
        if failed { _ = mac_revoke(pending); hide() }
    }

    private static func code(_ link: String) -> CGImage? {
        let f = CIFilter.qrCodeGenerator()
        f.message = Data(link.utf8)
        f.correctionLevel = "M"
        guard let i = f.outputImage else { return nil }
        return CIContext().createCGImage(i, from: i.extent)
    }
}

struct DeviceList: View {
    @Environment(\.dismiss) private var dismiss
    @State private var devices: [MacDevice] = []
    @State private var selected: UInt64?
    @State private var failed = false

    private func load() {
        var list = [MacDevice](repeating: MacDevice(), count: 33)
        let count = mac_devices(&list, 33)
        guard count >= 0 else { failed = true; return }
        devices = Array(list.prefix(Int(count)))
    }

    var body: some View {
        VStack {
            Text("Paired devices").font(.blood(20, .title3))
            if devices.isEmpty { Text("No active invitations or devices.") }
            List(devices, id: \.id) { d in
                HStack {
                    VStack(alignment: .leading) {
                        Text(withUnsafeBytes(of: d.name) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) })
                        Text(d.control ? "Remote control" : "View only").foregroundStyle(Blood.dim)
                        if d.expires > 0 { Text("Pending · expires \(Date(timeIntervalSince1970: Double(d.expires)), style: .time)") }
                        if d.last_used > 0 { Text("Last used \(Date(timeIntervalSince1970: Double(d.last_used)), style: .relative) ago") }
                    }.font(.blood(13))
                    Spacer()
                    Button("Revoke", role: .destructive) { selected = d.id }
                }
            }
            Button("Done") { dismiss() }.buttonStyle(StampButton())
        }
        .padding().frame(width: 440, height: 420).preferredColorScheme(.dark)
        .onAppear(perform: load)
        .onReceive(Timer.publish(every: 3, on: .main, in: .common).autoconnect()) { _ in
            if selected == nil && !failed { load() }
        }
        .alert("Revoke access?", isPresented: Binding(get: { selected != nil }, set: { if !$0 { selected = nil } })) {
            Button("Revoke", role: .destructive) {
                if let id = selected { failed = !mac_revoke(id); load() }
                selected = nil
            }
            Button("Cancel", role: .cancel) { selected = nil }
        } message: {
            Text(selected == 0 ? "Every device using the original shared key will need a new invitation." : "This device will disconnect immediately. Pair it again to restore access.")
        }
        .alert("Couldn’t update access", isPresented: $failed) { Button("OK") {} }
    }
}
