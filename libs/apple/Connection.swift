import Security
import SwiftUI

struct Connection: Codable, Identifiable, Hashable {
    var id = UUID()
    var name = ""
    var host = ""
    var port = 4900
    var layout = "us"

    /// The computer that `local.env` named when the app was built, if any.
    static let preset: Connection? = {
        let info = { (k: String) in Bundle.main.object(forInfoDictionaryKey: k) as? String ?? "" }
        let host = info("VeinHost"), name = info("VeinName")
        guard !host.isEmpty else { return nil }
        return Connection(id: UUID(uuidString: "7E1A0001-0000-4000-8000-000000004900")!, name: name.isEmpty ? host : name, host: host)
    }()
    var address: String { port == 4900 ? host : "\(host):\(port)" }
}

final class ConnectionStore: ObservableObject {
    @Published var list: [Connection] { didSet { save() } }

    init() {
        if let d = UserDefaults.standard.data(forKey: "connections"), let l = try? JSONDecoder().decode([Connection].self, from: d) { list = l }
        else { list = Connection.preset.map { [$0] } ?? [] }
        // `devicectl ... process launch` can hand the preset connection its key, so the key is never in the app itself.
        if let hex = ProcessInfo.processInfo.environment["VEIN_KEY"], let preset = Connection.preset, KeyStore.parse(hex) != nil {
            if !list.contains(where: { $0.id == preset.id }) { list.insert(preset, at: 0) }
            KeyStore.set(hex, for: preset.id)
        }
        #if DEBUG
        if let l = ProcessInfo.processInfo.environment["VEIN_LAYOUT"], !list.isEmpty { list[0].layout = l }
        if let p = ProcessInfo.processInfo.environment["VEIN_PORT"].flatMap(Int.init), !list.isEmpty { list[0].port = p }
        #endif
    }

    private func save() {
        #if DEBUG
        // A test's own port or layout must not end up in the real app's settings.
        let env = ProcessInfo.processInfo.environment
        if env["VEIN_PORT"] != nil || env["VEIN_LAYOUT"] != nil { return }
        #endif
        UserDefaults.standard.set(try? JSONEncoder().encode(list), forKey: "connections")
    }

    func put(_ c: Connection) {
        if let i = list.firstIndex(where: { $0.id == c.id }) { list[i] = c } else { list.append(c) }
    }

    func remove(_ c: Connection) {
        KeyStore.remove(c.id)
        list.removeAll { $0.id == c.id }
    }
}

/// A computer that a scanned code offers: vein://HOST:PORT?name=NAME&key=KEY
struct Invite {
    var connection: Connection
    let key: String

    init?(_ url: URL) {
        guard url.scheme?.lowercased() == "vein", let c = URLComponents(url: url, resolvingAgainstBaseURL: false), let host = c.host, !host.isEmpty,
              let key = c.queryItems?.first(where: { $0.name == "key" })?.value, KeyStore.parse(key) != nil else { return nil }
        let port = c.port ?? 4900
        guard (1...65535).contains(port) else { return nil }
        let name = c.queryItems?.first(where: { $0.name == "name" })?.value ?? ""
        // Shown in a question, so it stays on one line.
        connection = Connection(name: String(name.filter { !$0.isNewline }.prefix(40)), host: host.trimmingCharacters(in: ["[", "]"]), port: port)
        self.key = key
    }
}

/// Asks before it adds a computer from a link: a web page can open one too.
struct Pairing: ViewModifier {
    @EnvironmentObject private var store: ConnectionStore
    /// Runs before the question, to close what covers it.
    var before: () -> Void = {}
    let added: (Connection) -> Void
    @State private var invite: Invite?
    @State private var asking = false
    @State private var wrong = false

    private var known: Connection? { invite.flatMap { i in store.list.first { $0.host == i.connection.host && $0.port == i.connection.port } } }
    private var title: String {
        guard let c = invite?.connection else { return "" }
        let name = c.name.isEmpty ? c.address : c.name
        return known == nil ? "Add \(name)?" : "Replace the key of \(known!.name.isEmpty ? c.address : known!.name)?"
    }

    func body(content: Content) -> some View {
        content
            .onOpenURL { url in
                before()
                invite = Invite(url)
                // A sheet that is just closing would swallow the question.
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { if invite == nil { wrong = true } else { asking = true } }
            }
            .alert(title, isPresented: $asking) {
                Button(known == nil ? "Add and connect" : "Replace and connect") {
                    guard let i = invite else { return }
                    let c = known ?? i.connection
                    KeyStore.set(i.key, for: c.id)
                    store.put(c)
                    invite = nil
                    added(c)
                }
                Button("Cancel", role: .cancel) { invite = nil }
            } message: { Text("It is at \(invite?.connection.address ?? ""). Go on only if you just scanned the code of your own computer.") }
            .alert("This code does not work", isPresented: $wrong) { Button("OK") {} } message: { Text("It is not a whole Vein code. Show a new one on the computer and scan it again.") }
    }
}

/// Pre-shared keys, in this device's keychain only.
enum KeyStore {
    static func parse(_ text: String) -> [UInt8]? {
        let t = Array(text.trimmingCharacters(in: .whitespacesAndNewlines).utf8)
        guard t.count == 64 else { return nil }
        var out: [UInt8] = []
        for i in stride(from: 0, to: 64, by: 2) {
            guard let a = Character(UnicodeScalar(t[i])).hexDigitValue, let b = Character(UnicodeScalar(t[i + 1])).hexDigitValue else { return nil }
            out.append(UInt8(a << 4 | b))
        }
        return out
    }

    private static func query(_ id: UUID) -> [CFString: Any] {
        [kSecClass: kSecClassGenericPassword, kSecAttrService: "vein.key", kSecAttrAccount: id.uuidString]
    }

    #if DEBUG && os(macOS)
    /// Test builds take the key from the environment and leave the keychain alone.
    private static let given = ProcessInfo.processInfo.environment["VEIN_KEY"].flatMap(parse)
    #else
    private static let given: [UInt8]? = nil
    #endif

    @discardableResult static func set(_ hex: String, for id: UUID) -> Bool {
        if given != nil { return true }
        guard let key = parse(hex) else { return false }
        remove(id)
        var q = query(id)
        q[kSecValueData] = Data(key)
        q[kSecAttrAccessible] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
        return SecItemAdd(q as CFDictionary, nil) == errSecSuccess
    }

    static func get(_ id: UUID) -> [UInt8]? {
        if let given { return given }
        var q = query(id)
        q[kSecReturnData] = true
        var out: CFTypeRef?
        guard SecItemCopyMatching(q as CFDictionary, &out) == errSecSuccess, let d = out as? Data, d.count == 32 else { return nil }
        return Array(d)
    }

    static func remove(_ id: UUID) { SecItemDelete(query(id) as CFDictionary) }
}
