import Foundation
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

/// Only non-secret connection information is stored in user defaults.
struct Connection: Codable, Identifiable, Hashable {
    var id = UUID()
    var name = ""
    var host = ""
    var port = 4900
    var layout = "us"
    var viewOnly: Bool? // Older entries have no role.
    var replacing: UUID? // Keep the working connection until this one authenticates.
    var keyRevision: UUID? // Changes when a key is manually replaced, never derived from the key.

    static let preset: Connection? = {
        let info = { (k: String) in Bundle.main.object(forInfoDictionaryKey: k) as? String ?? "" }
        let host = info("VeinHost"), name = info("VeinName")
        guard !host.isEmpty else { return nil }
        return Connection(id: UUID(uuidString: "7E1A0001-0000-4000-8000-000000004900")!, name: name.isEmpty ? host : name, host: host)
    }()
    var address: String { port == 4900 ? host : "\(host.contains(":") ? "[\(host)]" : host):\(port)" }

    func sameEndpoint(as other: Connection) -> Bool {
        func name(_ h: String) -> String { h.hasSuffix(".") ? String(h.dropLast()) : h }
        guard port == other.port else { return false }
        if name(host).caseInsensitiveCompare(name(other.host)) == .orderedSame { return true }
        var a = in6_addr(), b = in6_addr()
        guard inet_pton(AF_INET6, host, &a) == 1, inet_pton(AF_INET6, other.host, &b) == 1 else { return false }
        return withUnsafeBytes(of: a) { left in withUnsafeBytes(of: b) { left.elementsEqual($0) } }
    }

    /// Renaming a computer, changing its layout or finishing a claim can
    /// leave a session running. A different key, address or role cannot.
    func sameAccess(as other: Connection) -> Bool {
        id == other.id && keyRevision == other.keyRevision && viewOnly == other.viewOnly && sameEndpoint(as: other)
    }

    func put(in list: inout [Connection]) {
        guard let i = list.firstIndex(where: { $0.id == id }) else { list.append(self); return }
        if !sameAccess(as: list[i]) {
            // A pending replacement was approved for the old access only.
            for j in list.indices where list[j].replacing == id { list[j].replacing = nil }
        }
        list[i] = self
    }

    /// Only retire the row the user agreed to replace. A retry can finish
    /// after an edit, deletion or another successful pairing on the Mac.
    func confirm(in list: inout [Connection]) -> UUID? {
        guard let i = list.firstIndex(of: self), let replacing, replacing != id else { return nil }
        list[i].replacing = nil
        guard let old = list.firstIndex(where: { $0.id == replacing && sameEndpoint(as: $0) }) else { return nil }
        list.remove(at: old)
        return replacing
    }

    static func validHost(_ host: String, numericOnly: Bool = false) -> Bool {
        guard !host.isEmpty, host.utf8.count <= 253, !host.utf8.contains(0) else { return false }
        var ip6 = in6_addr()
        if inet_pton(AF_INET6, host, &ip6) == 1 {
            return withUnsafeBytes(of: ip6) { bytes in
                if bytes.prefix(10).allSatisfy({ $0 == 0 }), bytes[10] == 255, bytes[11] == 255 {
                    return bytes[12] > 0 && bytes[12] < 224
                }
                // Link-local IPv6 needs an interface zone on the receiving
                // device. An unscoped invitation cannot address it.
                return bytes[0] != 0xff && !(bytes[0] == 0xfe && bytes[1] & 0xc0 == 0x80) &&
                    bytes.contains(where: { $0 != 0 })
            }
        }
        var ip4 = in_addr()
        if inet_pton(AF_INET, host, &ip4) == 1 {
            let first = UInt32(bigEndian: ip4.s_addr) >> 24
            return first > 0 && first < 224
        }
        guard !numericOnly else { return false }
        let dns = host.hasSuffix(".") ? host.dropLast() : host[...]
        guard !dns.allSatisfy({ $0.isNumber || $0 == "." }) else { return false }
        return dns.split(separator: ".", omittingEmptySubsequences: false).allSatisfy { part in
            (1...63).contains(part.utf8.count) && part.first != "-" && part.last != "-" &&
                part.allSatisfy { $0.isASCII && ($0.isLetter || $0.isNumber || $0 == "-") }
        }
    }
}

/// A Bonjour advertisement can help identify a saved endpoint. It must
/// never rewrite a saved host, port or role, or supply an invitation.
struct NearbyDisplay: Identifiable, Equatable {
    let id: String
    let host: String
    let port: Int
    let version: String
    private let aliases: [String]

    init?(name: String, port: Int, hostName: String?, addresses: [Data], binding: String, version: String) {
        guard (1...65535).contains(port), !name.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty,
              name.rangeOfCharacter(from: .controlCharacters.union(.newlines)) == nil else { return nil }
        id = name
        self.port = port
        self.version = version.range(of: #"^[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}$"#, options: .regularExpression) == nil ? "" : version
        if Connection.validHost(binding, numericOnly: true) {
            // A VM may be bound to only one address of a multihomed server.
            host = binding
            aliases = []
        } else {
            let ips = addresses.compactMap(Self.numericAddress)
            if let hostName, Connection.validHost(hostName) { host = hostName }
            else if let first = ips.first { host = first }
            else { return nil }
            aliases = ips
        }
    }

    private static func numericAddress(_ data: Data) -> String? {
        var storage = sockaddr_storage()
        guard data.count >= MemoryLayout<sockaddr_in>.size, data.count <= MemoryLayout.size(ofValue: storage) else { return nil }
        _ = withUnsafeMutableBytes(of: &storage) { data.copyBytes(to: $0) }
        var text = [CChar](repeating: 0, count: Int(NI_MAXHOST))
        let rc = withUnsafePointer(to: &storage) { p in
            p.withMemoryRebound(to: sockaddr.self, capacity: 1) {
                getnameinfo($0, socklen_t(data.count), &text, socklen_t(text.count), nil, 0, NI_NUMERICHOST)
            }
        }
        guard rc == 0 else { return nil }
        let address = String(cString: text)
        return Connection.validHost(address, numericOnly: true) ? address : nil
    }

    var suggestion: Connection { Connection(name: id, host: host, port: port) }

    func matches(_ connection: Connection) -> Bool {
        guard connection.port == port else { return false }
        return suggestion.sameEndpoint(as: connection) ||
            aliases.contains { Connection(host: $0, port: port).sameEndpoint(as: connection) }
    }

    func saved(in list: [Connection]) -> Connection? {
        let rows = list.filter(matches)
        return rows.count == 1 ? rows.first : nil
    }
}

struct PairingLink: Equatable {
    let url: URL
    var nearby: NearbyDisplay?

    init(_ url: URL, nearby: NearbyDisplay? = nil) {
        self.url = url
        self.nearby = nearby
    }

    init(text: String, nearby: NearbyDisplay? = nil) {
        self.init(URL(string: text.trimmingCharacters(in: .whitespacesAndNewlines)) ?? URL(string: "vein:invalid")!, nearby: nearby)
    }
}

/// Also recognise original shared-key links. Never let a second query
/// parameter or a display name change the endpoint shown for confirmation.
struct Invite {
    let connection: Connection
    let key: String
    let oneTime: Bool
    let viewOnly: Bool

    init?(_ url: URL) {
        guard url.scheme?.lowercased() == "vein", url.absoluteString.utf8.count <= 2048,
              let c = URLComponents(url: url, resolvingAgainstBaseURL: false),
              c.user == nil, c.password == nil, c.fragment == nil, c.path.isEmpty || c.path == "/",
              var host = c.host, let items = c.queryItems,
              Set(items.map(\.name)).count == items.count else { return nil }
        if host.first == "[" && host.last == "]" { host = String(host.dropFirst().dropLast()) }
        let authority = url.absoluteString.dropFirst("vein://".count).prefix { !"/?#".contains($0) }
        if c.port == nil && authority.contains(":") && !authority.hasSuffix("]") { return nil }
        let port = c.port ?? 4900
        guard Connection.validHost(host), (1...65535).contains(port) else { return nil }
        let credentials = items.filter { $0.name == "key" || $0.name == "invite" }
        guard credentials.count == 1, let key = credentials[0].value, Self.parseKey(key) != nil else { return nil }
        let name = items.first(where: { $0.name == "name" })?.value ?? ""
        let role = items.first(where: { $0.name == "role" })?.value ?? ""
        guard ["", "view", "control"].contains(role), name.utf8.count <= 255,
              name.rangeOfCharacter(from: .controlCharacters.union(.newlines)) == nil else { return nil }
        oneTime = credentials[0].name == "invite"
        viewOnly = role == "view"
        connection = Connection(name: String(name.trimmingCharacters(in: .whitespaces).prefix(40)),
                                host: host, port: port, viewOnly: viewOnly)
        self.key = key
    }

    /// SwiftUI alerts have one message. Keep the actual endpoint, access and
    /// any discovery warning together, even when replacing a saved display.
    func confirmation(nearby: NearbyDisplay?, replacing: Bool) -> String {
        var lines = ["\(connection.address) · \(viewOnly ? "View only" : "Remote control")"]
        if let nearby, !nearby.matches(connection) {
            lines.append("Nearby advertised \(nearby.suggestion.address). The addresses differ. Check both with the owner before connecting.")
        }
        lines.append(oneTime ? "This invitation pairs only this device." : "This link uses a shared key.")
        if replacing { lines.append("Your current connection stays available until the new key works.") }
        lines.append("Only connect to a computer you trust.")
        return lines.joined(separator: "\n\n")
    }

    static func parseKey(_ text: String) -> [UInt8]? {
        let t = Array(text.utf8)
        guard t.count == 64 else { return nil }
        var out: [UInt8] = []
        for i in stride(from: 0, to: 64, by: 2) {
            guard let a = Character(UnicodeScalar(t[i])).hexDigitValue, let b = Character(UnicodeScalar(t[i + 1])).hexDigitValue else { return nil }
            out.append(UInt8(a << 4 | b))
        }
        return out.contains(where: { $0 != 0 }) ? out : nil
    }

    /// Re-scanning an interrupted claim must use the saved device key.
    /// A different invitation gets a new Keychain item, even at the same host.
    func proposed(replacing old: Connection?, in list: [Connection], read: (UUID) -> [UInt8]?) -> Connection {
        if let token = Self.parseKey(key) {
            for row in list where row.sameEndpoint(as: connection) && (row.viewOnly == true) == viewOnly {
                if let value = read(row.id), value.count == (oneTime ? 64 : 32),
                   value.suffix(32).elementsEqual(token) { return row }
            }
        }
        var c = connection
        c.id = UUID()
        if let old, old.sameEndpoint(as: c), list.contains(old) {
            c.replacing = old.id
            c.layout = old.layout
            if !old.name.isEmpty { c.name = old.name }
        }
        return c
    }
}
