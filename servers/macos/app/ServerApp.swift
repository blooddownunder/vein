import ServiceManagement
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
            Toggle("Share This Mac", isOn: $share.on)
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

final class Share: ObservableObject {
    @Published var on = UserDefaults.standard.bool(forKey: "share") {
        didSet { UserDefaults.standard.set(on, forKey: "share"); apply() }
    }
    @Published var display = UInt32(UserDefaults.standard.integer(forKey: "display")) {
        didSet { UserDefaults.standard.set(Int(display), forKey: "display"); mac_share_display(display) }
    }
    @Published private(set) var status = MacShare()
    @Published private(set) var canSee = CGPreflightScreenCaptureAccess()
    @Published private(set) var canType = AXIsProcessTrusted()
    @Published private(set) var client = ""
    @Published private(set) var error = ""
    let key = ServerKey.load()
    static let port: UInt16 = 4900

    var ready: Bool { on && canSee && canType }
    var line: String {
        if !on { return "Not shared" }
        if !status.running { return error.isEmpty ? "Starting" : error }
        if !canSee { return "Needs permission to record the screen" }
        return status.connected ? "Seen by \(client)" : "Waiting for a client"
    }

    init() {
        apply()
        Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in self?.look() }
    }

    private func apply() {
        if on, !status.running {
            mac_share_display(display)
            _ = key.withUnsafeBufferPointer { mac_share_start($0.baseAddress, Self.port, ProcessInfo.processInfo.environment["VEIN_STATS"] != nil) }
        }
        if mac_share_status().running { mac_share_allow(on) }
        look()
    }

    private func look() {
        let s = mac_share_status()
        func text<T>(_ t: T) -> String { withUnsafeBytes(of: t) { String(decoding: $0.prefix { $0 != 0 }, as: UTF8.self) } }
        let who = text(s.client), bad = text(s.error)
        if s.connected != status.connected || s.running != status.running { status = s }
        if who != client { client = who }
        if bad != error { error = bad }
        let see = CGPreflightScreenCaptureAccess(), type = AXIsProcessTrusted()
        if see != canSee { canSee = see }
        if type != canType { canType = type }
    }
}

enum ServerKey {
    private static let item: [CFString: Any] = [kSecClass: kSecClassGenericPassword, kSecAttrService: "vein.server.key", kSecAttrAccount: "this Mac"]

    /// The key of this Mac, made the first time.
    static func load() -> [UInt8] {
        #if DEBUG
        // Test builds leave the keychain alone.
        if let t = ProcessInfo.processInfo.environment["VEIN_KEY"], t.count == 64 { return stride(from: 0, to: 64, by: 2).compactMap { UInt8(t.dropFirst($0).prefix(2), radix: 16) } }
        #endif
        var q = item, out: CFTypeRef?
        q[kSecReturnData] = true
        if SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess, let d = out as? Data, d.count == 32 { return Array(d) }
        var key = [UInt8](repeating: 0, count: 32)
        guard SecRandomCopyBytes(nil, 32, &key) == errSecSuccess else { fatalError("no random numbers") }
        var add = item
        add[kSecValueData] = Data(key)
        // It must work before anyone unlocks the screen.
        add[kSecAttrAccessible] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        SecItemAdd(add as CFDictionary, nil)
        return key
    }

    static func hex(_ key: [UInt8]) -> String { key.map { String(format: "%02x", $0) }.joined() }
}
