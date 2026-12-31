import Foundation
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

enum Net {
    /// A zone such as %en0 is local to this Mac. A phone cannot use it to
    /// reach a link-local IPv6 address. Prefer IPv4 and stable LAN IPv6.
    private static func priority(_ address: String) -> Int? {
        guard !address.utf8.contains(0) else { return nil }
        var v4 = in_addr()
        if inet_pton(AF_INET, address, &v4) == 1 {
            let ip = UInt32(bigEndian: v4.s_addr), first = ip >> 24
            return first != 0 && first != 127 && first < 224 && ip >> 16 != 0xa9fe ? 0 : nil
        }
        var v6 = in6_addr()
        guard inet_pton(AF_INET6, address, &v6) == 1 else { return nil }
        return withUnsafeBytes(of: v6) { bytes in
            if bytes[0] & 0xfe == 0xfc { return 1 } // unique local
            return bytes[0] & 0xe0 == 0x20 ? 2 : nil // global unicast
        }
    }

    static func preferred(_ candidates: [(interface: String, address: String)]) -> [String] {
        var groups = [[String]](repeating: [], count: 6)
        var seen: Set<String> = []
        for item in candidates {
            guard let rank = priority(item.address), seen.insert(item.address).inserted else { continue }
            // On a Mac, Ethernet and Wi-Fi both use en* interfaces. Keep
            // bridges and tunnels selectable without making them the default.
            groups[rank + (item.interface.hasPrefix("en") ? 0 : 3)].append(item.address)
        }
        return groups.flatMap { $0 }
    }

    static func addresses() -> [String] {
        var list: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&list) == 0, let first = list else { return [] }
        defer { freeifaddrs(first) }
        var candidates: [(String, String)] = []
        for p in sequence(first: first, next: { $0.pointee.ifa_next }) {
            let i = p.pointee
            guard let a = i.ifa_addr, i.ifa_flags & UInt32(IFF_LOOPBACK) == 0,
                  i.ifa_flags & UInt32(IFF_UP) != 0 else { continue }
            let size: Int
            switch Int32(a.pointee.sa_family) {
            case AF_INET: size = MemoryLayout<sockaddr_in>.size
            case AF_INET6: size = MemoryLayout<sockaddr_in6>.size
            default: continue
            }
            var name = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            if getnameinfo(a, socklen_t(size), &name, socklen_t(name.count), nil, 0, NI_NUMERICHOST) == 0 {
                candidates.append((String(cString: i.ifa_name), String(cString: name)))
            }
        }
        return preferred(candidates)
    }

    static func invitation(address: String, port: UInt16, name: String, token: String, control: Bool) -> String? {
        guard priority(address) != nil, port != 0 else { return nil }
        let host = address.contains(":") ? "[\(address)]" : address
        guard var c = URLComponents(string: "vein://\(host):\(port)") else { return nil }
        let clean = name.trimmingCharacters(in: .whitespacesAndNewlines)
        let usable = !clean.isEmpty && clean.utf8.count <= 255 && clean.rangeOfCharacter(from: .controlCharacters.union(.newlines)) == nil
        c.queryItems = [URLQueryItem(name: "name", value: usable ? clean : "Mac"),
                        URLQueryItem(name: "invite", value: token),
                        URLQueryItem(name: "role", value: control ? "control" : "view")]
        // The Go viewer interprets plus as a space and rejects unescaped semicolons.
        return c.url?.absoluteString.replacingOccurrences(of: "+", with: "%2B").replacingOccurrences(of: ";", with: "%3B")
    }
}
