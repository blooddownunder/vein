import Foundation
#if canImport(Combine)
import Combine
#endif

enum KeyStore {
    static func parse(_ text: String) -> [UInt8]? {
        Invite.parseKey(text.trimmingCharacters(in: .whitespacesAndNewlines))
    }

    @discardableResult static func set(_ hex: String, for id: UUID) -> Bool {
        guard let key = parse(hex) else { return false }
        return write(Data(key), for: id)
    }

    // One atomic Keychain item survives a network change or crash between
    // saving the device key and receiving the authenticated acknowledgement.
    static func save(_ i: Invite, for id: UUID) -> Bool {
        if !i.oneTime { return set(i.key, for: id) }
        guard let token = parse(i.key) else { return false }
        if let old = value(id), old.count == 64, old.suffix(32).elementsEqual(token) { return true }
        guard let key = randomKey() else { return false }
        return write(Data(key + token), for: id)
    }

    static func get(_ id: UUID) -> [UInt8]? { value(id).map { Array($0.prefix(32)) } }

    static func confirmed(_ id: UUID, pending: [UInt8]) -> Bool {
        guard value(id) == pending else { return false }
        return pending.count == 32 || write(Data(pending.prefix(32)), for: id)
    }
}

final class ConnectionStore: ObservableObject {
    @Published var list: [Connection] { didSet { save() } }
    private let defaults: UserDefaults
    #if os(macOS)
    let reopen = PassthroughSubject<UUID, Never>()
    #endif

    init(defaults: UserDefaults = .standard) {
        self.defaults = defaults
        if let d = defaults.data(forKey: "connections"), let l = try? JSONDecoder().decode([Connection].self, from: d) { list = l }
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
        defaults.set(try? JSONEncoder().encode(list), forKey: "connections")
    }

    func put(_ c: Connection) {
        var rows = list
        c.put(in: &rows)
        list = rows
    }

    func edit(_ c: Connection, key: String) -> Bool {
        var row = c
        row.host = row.host.trimmingCharacters(in: .whitespaces)
        if !key.isEmpty {
            guard KeyStore.set(key, for: row.id) else { return false }
            row.keyRevision = UUID()
            row.viewOnly = nil
            row.replacing = nil
        } else {
            // Pairing may have finished while the edit sheet was open.
            guard let current = list.first(where: { $0.id == c.id }) else { return false }
            row.replacing = current.replacing
            row.keyRevision = current.keyRevision
            row.viewOnly = current.viewOnly
        }
        put(row)
        return true
    }

    func remove(_ c: Connection) {
        KeyStore.remove(c.id)
        list.removeAll { $0.id == c.id }
    }

    func confirmed(_ c: Connection, value: [UInt8]) {
        // A rename during authentication must survive, even when SwiftUI has
        // not yet delivered the edit to the open window. Recheck access first.
        guard let current = list.first(where: { $0.sameAccess(as: c) }),
              KeyStore.confirmed(c.id, pending: value) else { return }
        var rows = list
        let retired = current.confirm(in: &rows)
        list = rows
        if let retired { KeyStore.remove(retired) }
    }
}
