import ServiceManagement
import Security
import SwiftUI

/// Shares this Mac's screen with Vein clients. It lives in the menu bar.
@main
struct VeinServerApp: App {
    @StateObject private var share = Share()
    @Environment(\.openWindow) private var openWindow

    init() { Blood.loadFonts() }

    var body: some Scene {
        MenuBarExtra {
            Text(share.line)
            Divider()
            Toggle("Share This Mac", isOn: $share.on).disabled(!share.on && !share.canSee)
            Button("Open Vein Server…") { show() }
            Divider()
            Button("Quit") { NSApp.terminate(nil) }.keyboardShortcut("q")
        } label: {
            // Someone at the Mac must see that it is being watched.
            Image(systemName: share.status.connected ? "drop.fill" : share.on ? "drop" : "drop.degreesign.slash")
                .accessibilityLabel("Vein Server: " + share.line)
                .task { if !share.ready { show() } }
        }
        Window("Vein Server", id: "server") { ServerWindow().environmentObject(share) }
            .defaultSize(width: 460, height: 600).windowResizability(.contentSize).windowStyle(.hiddenTitleBar).windowBackgroundDragBehavior(.enabled)
    }

    private func show() {
        openWindow(id: "server")
        NSApp.activate()
    }
}

final class Share: NSObject, ObservableObject, NetServiceDelegate {
    @Published var on = UserDefaults.standard.bool(forKey: "share") {
        didSet { UserDefaults.standard.set(on, forKey: "share"); apply() }
    }
    @Published var discoverable = UserDefaults.standard.bool(forKey: "discovery") {
        didSet { UserDefaults.standard.set(discoverable, forKey: "discovery"); publish() }
    }
    private var service: NetService?
    @Published var display = UInt32(UserDefaults.standard.integer(forKey: "display")) {
        didSet { UserDefaults.standard.set(Int(display), forKey: "display"); mac_share_display(display) }
    }
    @Published private(set) var status = MacShare()
    @Published private(set) var canSee = CGPreflightScreenCaptureAccess()
    @Published private(set) var canType = AXIsProcessTrusted()
    @Published private(set) var client = ""
    @Published private(set) var error = ""
    @Published private(set) var discoveryIssue = false
    @Published private var needsKey = false
    static let port: UInt16 = 4900

    var ready: Bool { on && status.allowed && canSee && canType && error.isEmpty }
    var line: String {
        if !canSee { return "Allow Screen Recording to start sharing" }
        if !on { return "Not shared" }
        if needsKey { return "Unlock Keychain, then turn sharing off and on." }
        if !status.running { return error.isEmpty ? "Starting" : "\(error). Reopen Vein Server to retry." }
        if status.connected { return "Seen by \(client)" }
        if !canType { return "Allow Accessibility for keyboard and mouse" }
        return "Waiting for a client"
    }

    override init() {
        super.init()
        apply()
        Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in self?.look() }
    }

    private func apply() {
        // Consent can change while the app is closed or between timer ticks.
        // Granting it again must not turn the switch back on.
        if on && !CGPreflightScreenCaptureAccess() {
            canSee = false
            on = false
            return
        }
        if on, canSee, !status.running {
            guard let key = ServerKey.load() else { needsKey = true; return }
            needsKey = false
            mac_share_display(display)
            _ = key.withUnsafeBufferPointer { mac_share_start($0.baseAddress, Self.port, ProcessInfo.processInfo.environment["VEIN_STATS"] != nil) }
        }
        if mac_share_status().running { mac_share_allow(on && canSee) }
        look()
        publish()
    }

    private func publish() {
        service?.delegate = nil
        service?.stop()
        service = nil
        discoveryIssue = false
        guard on, status.allowed, discoverable else { return }
        // An empty Bonjour instance name uses the system's computer name.
        let name = ""
        let display = NetService(domain: "local.", type: "_vein._udp.", name: name, port: Int32(Self.port))
        if let v = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String {
            display.setTXTRecord(NetService.data(fromTXTRecord: ["version": Data(v.utf8)]))
        }
        display.delegate = self
        service = display
        display.publish()
    }

    func netService(_ sender: NetService, didNotPublish errorDict: [String: NSNumber]) {
        if sender === service { discoveryIssue = true }
    }

    private func look() {
        let s = mac_share_status()
        func text<T>(_ t: T) -> String { withUnsafeBytes(of: t) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) } }
        let who = text(s.client), bad = text(s.error)
        if s.connected != status.connected || s.running != status.running || s.allowed != status.allowed { status = s }
        if who != client { client = who }
        if bad != error { error = bad }
        let see = CGPreflightScreenCaptureAccess(), type = AXIsProcessTrusted()
        if type != canType { canType = type }
        if see != canSee { canSee = see }
        if on && (!see || (s.running && !s.allowed)) {
            // System Stop and permission revocation persist like the switch.
            on = false
        }
    }
}

enum ServerKey {
    private static let item: [CFString: Any] = [kSecClass: kSecClassGenericPassword, kSecAttrService: "vein.server.key", kSecAttrAccount: "this Mac"]

    /// The key of this Mac, made the first time.
    static func load() -> [UInt8]? {
        #if DEBUG
        // Test builds leave the keychain alone.
        if let t = ProcessInfo.processInfo.environment["VEIN_KEY"] {
            guard t.count == 64 else { return nil }
            let value = stride(from: 0, to: 64, by: 2).compactMap { UInt8(t.dropFirst($0).prefix(2), radix: 16) }
            return value.count == 32 ? value : nil
        }
        #endif
        var q = item, out: CFTypeRef?
        q[kSecReturnData] = true
        let status = SecItemCopyMatching(q as CFDictionary, &out)
        if status == errSecSuccess, let d = out as? Data, d.count == 32 { return Array(d) }
        guard status == errSecItemNotFound else { return nil }
        var key = [UInt8](repeating: 0, count: 32)
        guard SecRandomCopyBytes(nil, 32, &key) == errSecSuccess else { return nil }
        var add = item
        add[kSecValueData] = Data(key)
        // It must work before anyone unlocks the screen.
        add[kSecAttrAccessible] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        guard SecItemAdd(add as CFDictionary, nil) == errSecSuccess else { return nil }
        return key
    }
}
