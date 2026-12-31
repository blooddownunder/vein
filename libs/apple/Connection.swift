import Security
import SwiftUI

/// Asks before it adds a computer from a link: a web page can open one too.
struct Pairing: ViewModifier {
    @EnvironmentObject private var store: ConnectionStore
    /// Runs before the question, to close what covers it.
    var before: () -> Void = {}
    @Binding var pasted: PairingLink?
    let added: (Connection) -> Void
    @State private var invite: Invite?
    @State private var known: Connection?
    @State private var message = ""
    @State private var presenting = false
    @State private var asking = false
    @State private var wrong = false
    @State private var savingFailed = false

    private func receive(_ link: PairingLink) {
        guard !presenting, !asking, !wrong, !savingFailed else { return }
        presenting = true
        before()
        invite = Invite(link.url)
        known = invite.flatMap { i in store.list.first { $0.sameEndpoint(as: i.connection) } }
        message = invite?.confirmation(nearby: link.nearby, replacing: known != nil) ?? ""
        // A sheet that is just closing would swallow the question.
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) {
            presenting = false
            if invite == nil { wrong = true } else { asking = true }
        }
    }

    private var title: String {
        guard let c = invite?.connection else { return "" }
        let name = c.name.isEmpty ? c.address : c.name
        return known == nil ? "Add \(name)?" : "Replace the key of \(known!.name.isEmpty ? c.address : known!.name)?"
    }

    func body(content: Content) -> some View {
        content
            .onOpenURL { receive(PairingLink($0)) }
            .onChange(of: pasted) { _, link in
                if let link { pasted = nil; receive(link) }
            }
            .alert(title, isPresented: $asking) {
                Button(known == nil ? "Add and connect" : "Replace and connect") {
                    guard let i = invite else { return }
                    invite = nil
                    let c = i.proposed(replacing: known, in: store.list, read: KeyStore.value)
                    guard KeyStore.save(i, for: c.id) else { savingFailed = true; return }
                    store.put(c)
                    added(c)
                }
                Button("Cancel", role: .cancel) { invite = nil }
            } message: {
                Text(verbatim: message)
            }
            .alert("Couldn’t save the pairing", isPresented: $savingFailed) { Button("OK") {} } message: { Text("Unlock this device and allow Vein to use Keychain, then try again.") }
            .alert("This code does not work", isPresented: $wrong) { Button("OK") {} } message: { Text("It is not a whole Vein code. Show a new one on the computer and scan it again.") }
    }
}

/// Pre-shared keys, in this device's keychain only.
extension KeyStore {
    private static func query(_ id: UUID) -> [CFString: Any] {
        [kSecClass: kSecClassGenericPassword, kSecAttrService: "vein.key", kSecAttrAccount: id.uuidString]
    }

    #if DEBUG && os(macOS)
    /// Test builds take the key from the environment and leave the keychain alone.
    private static let given = ProcessInfo.processInfo.environment["VEIN_KEY"].flatMap(parse)
    #else
    private static let given: [UInt8]? = nil
    #endif

    static func randomKey() -> [UInt8]? {
        var key = [UInt8](repeating: 0, count: 32)
        return SecRandomCopyBytes(nil, key.count, &key) == errSecSuccess ? key : nil
    }

    static func write(_ data: Data, for id: UUID) -> Bool {
        if given != nil { return true }
        var q = query(id)
        let change = [kSecValueData: data] as CFDictionary
        let status = SecItemUpdate(q as CFDictionary, change)
        if status != errSecItemNotFound { return status == errSecSuccess }
        q[kSecValueData] = data
        q[kSecAttrAccessible] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
        return SecItemAdd(q as CFDictionary, nil) == errSecSuccess
    }

    static func value(_ id: UUID) -> [UInt8]? {
        if let given { return given }
        var q = query(id)
        q[kSecReturnData] = true
        var out: CFTypeRef?
        guard SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess, let d = out as? Data, d.count == 32 || d.count == 64 else { return nil }
        return Array(d)
    }

    static func remove(_ id: UUID) { SecItemDelete(query(id) as CFDictionary) }
}
