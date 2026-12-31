import Foundation
#if canImport(Darwin)
import Darwin
#else
import Glibc
#endif

@main struct InvitationTests {
    static func main() throws {
        let key = String(repeating: "aB", count: 32)
        let choices = Net.preferred([("utun0", "10.0.0.2"), ("en0", "2001:db8::10"), ("en0", "fe80::a%en0"),
                                    ("en0", "fd00::1"), ("en0", "192.0.2.5"), ("en1", "192.0.2.5")])
        precondition(choices == ["192.0.2.5", "fd00::1", "2001:db8::10", "10.0.0.2"])
        for invalid in ["127.0.0.1", "::1", "169.254.1.8", "fe80::3", "::", "0.0.0.0", "ff02::1", "bad"] {
            precondition(Net.invitation(address: invalid, port: 4900, name: "Mac", token: key, control: true) == nil)
        }
        for addr in choices {
            let generated = Net.invitation(address: addr, port: 4901, name: "Work + café; A&B", token: key, control: false)!
            precondition(!generated.contains("+") && !generated.contains(";"))
            let read = Invite(URL(string: generated)!)!
            precondition(read.connection.name == "Work + café; A&B" && read.connection.host == addr)
            precondition(read.connection.port == 4901 && read.key == key && read.oneTime && read.viewOnly)
        }
        precondition(!Net.addresses().contains("127.0.0.1"))
        let link = "vein://[fd00::b]:4901?invite=\(key)&name=Work%20Mac&role=view"
        let i = Invite(URL(string: link)!)!
        precondition(i.viewOnly && i.oneTime && i.connection.name == "Work Mac")
        precondition(i.connection.host == "fd00::b" && i.connection.address == "[fd00::b]:4901")
        precondition(Invite.parseKey(key) == [UInt8](repeating: 0xab, count: 32))
        let legacy = Invite(URL(string: "vein://computer.local?key=\(key)")!)!
        precondition(!legacy.oneTime && !legacy.viewOnly && legacy.connection.port == 4900)
        precondition(legacy.connection.sameEndpoint(as: Connection(host: "COMPUTER.local.")))
        precondition(!legacy.connection.sameEndpoint(as: Connection(host: "computer.local", port: 4901)))
        precondition(i.connection.sameEndpoint(as: Connection(host: "fd00:0:0:0::b", port: 4901)))
        var ip = sockaddr_in()
        #if canImport(Darwin)
        ip.sin_len = UInt8(MemoryLayout<sockaddr_in>.size)
        #endif
        ip.sin_family = sa_family_t(AF_INET)
        precondition(inet_pton(AF_INET, "192.0.2.5", &ip.sin_addr) == 1)
        let addresses = [Data(), Data([255, 0]), withUnsafeBytes(of: ip) { Data($0) }]
        let nearby = NearbyDisplay(name: "Office", port: 4900, hostName: "computer.local.", addresses: addresses,
                                    binding: "bad", version: "0.2.0")!
        let pc = Connection(name: "Work PC", host: "192.0.2.5")
        precondition(nearby.matches(pc) && nearby.matches(legacy.connection))
        precondition(nearby.saved(in: [i.connection, pc]) == pc && nearby.version == "0.2.0")
        precondition(nearby.saved(in: [legacy.connection, pc]) == nil)
        precondition(!nearby.matches(Connection(host: pc.host, port: 4901)))
        let bound = NearbyDisplay(name: "VM", port: 4901, hostName: "computer.local.", addresses: addresses,
                                  binding: "fd00::b", version: "other")!
        precondition(bound.matches(i.connection) && bound.version.isEmpty)
        precondition(!bound.matches(Connection(host: "computer.local", port: 4901)))
        precondition(!bound.matches(Connection(host: pc.host, port: 4901)))
        precondition(NearbyDisplay(name: "VM\nHost", port: 4900, hostName: pc.host, addresses: [], binding: "", version: "") == nil)
        precondition(NearbyDisplay(name: "VM", port: 0, hostName: pc.host, addresses: [], binding: "", version: "") == nil)
        let pasted = PairingLink(text: "  \(link)\n", nearby: nearby)
        let reviewed = Invite(pasted.url)!
        precondition(!pasted.nearby!.matches(reviewed.connection) && reviewed.connection.address == i.connection.address)
        let warning = reviewed.confirmation(nearby: pasted.nearby, replacing: true)
        precondition(warning.hasPrefix("[fd00::b]:4901 · View only") && warning.contains("computer.local."))
        precondition(warning.contains("addresses differ") && warning.contains("stays available") && !warning.contains(key))
        let matched = reviewed.confirmation(nearby: bound, replacing: false)
        precondition(!matched.contains("addresses differ") && !matched.contains("stays available") && matched.contains("only this device"))
        let shared = legacy.confirmation(nearby: nearby, replacing: false)
        precondition(shared.contains("Remote control") && shared.contains("shared key") && !shared.contains(key))
        precondition(Invite(URL(string: "vein://pc?invite=\(key)&name=%20%20")!)!.connection.name.isEmpty)
        precondition(Connection.validHost("127.0.0.2", numericOnly: true))
        precondition(Connection.validHost("fd00::b", numericOnly: true))
        for invalid in ["0.0.0.0", "::", "fe80::1", "febf::2", "239.1.2.3", "::ffff:239.1.2.3", "lab.local.", "vein://lab"] {
            precondition(!Connection.validHost(invalid, numericOnly: true))
        }
        let data = try JSONEncoder().encode(i.connection)
        precondition(!String(decoding: data, as: UTF8.self).contains(key))
        var fields = try JSONSerialization.jsonObject(with: data) as! [String: Any]
        fields.removeValue(forKey: "viewOnly")
        let old = try JSONDecoder().decode(Connection.self, from: JSONSerialization.data(withJSONObject: fields))
        precondition(old.viewOnly == nil && old.host == "fd00::b")
        var working = old
        working.layout = "de"
        working.name = "My Mac"
        var list = [working]
        let next = i.proposed(replacing: working, in: list) { _ in [UInt8](repeating: 9, count: 32) }
        precondition(next.id != working.id && next.replacing == working.id && next.viewOnly == true)
        precondition(next.layout == "de" && next.name == "My Mac")
        list.append(next)
        let saved = try JSONEncoder().encode(list)
        precondition(!String(decoding: saved, as: UTF8.self).contains(key))
        list = try JSONDecoder().decode([Connection].self, from: saved)
        precondition(list.first == working)
        let repeated = Invite(URL(string: link)!)!
        let retry = repeated.proposed(replacing: working, in: list) { id in
            id == next.id ? [UInt8](repeating: 32, count: 32) + Invite.parseKey(key)! : nil
        }
        precondition(retry == next)
        var rename = working
        rename.name = "New name"
        rename.layout = "fr"
        precondition(rename.sameAccess(as: working))
        var rekeyed = list
        rename.keyRevision = UUID()
        precondition(!rename.sameAccess(as: working))
        rename.put(in: &rekeyed)
        precondition(rekeyed.count == 2 && rekeyed[1].replacing == nil)
        precondition(retry.confirm(in: &rekeyed) == nil && rekeyed[0] == rename)
        var moved = working
        moved.port += 1
        precondition(!moved.sameAccess(as: working))
        var differentRole = working
        differentRole.viewOnly = true
        precondition(!differentRole.sameAccess(as: working))
        var deleted = [working]
        precondition(retry.confirm(in: &deleted) == nil && deleted == [working])
        var edited = list
        edited[0].port = 4950
        precondition(retry.confirm(in: &edited) == nil && edited.count == 2)
        precondition(retry.confirm(in: &list) == working.id)
        precondition(list.count == 1 && list[0].id == next.id && list[0].replacing == nil && list[0].viewOnly == true)
        precondition(next.sameAccess(as: list[0]))
        let controller = Invite(URL(string: link.replacingOccurrences(of: "role=view", with: "role=control"))!)!
        let changed = controller.proposed(replacing: list[0], in: list) { _ in nil }
        precondition(changed.viewOnly == false && changed.id != next.id)
        for bad in [link + "&invite=\(key)", link + "&key=\(key)", link + "&role=control", link + "#abc",
                    "vein://user@pc:4900?invite=\(key)", "vein://pc:0?key=\(key)", "vein://pc:4900?invite=short",
                    "vein://pc:4900?key=\(String(repeating: "0", count: 64))", "vein://pc:65536?key=\(key)",
                    "vein://pc:4900?key=\(key)&name=two%0Alines", "vein://pc:4900?key=\(key)&role=admin",
                    "vein://pc:?key=\(key)", "vein://[fd00::1]:?key=\(key)", "vein://pc:99999999999999999999999?key=\(key)",
                    "vein://pc:4900?key=\(key)&name=lab%E2%80%AE", "vein://[::ffff:224.0.0.1]?key=\(key)",
                    "vein://[::]:4900?invite=\(key)", "vein://224.0.0.1:4900?invite=\(key)"] {
            if let url = URL(string: bad) { precondition(Invite(url) == nil) }
        }
        print("Apple: invitation formats, nearby endpoints, migration, interrupted replacement, role changes and confirmation passed.")
    }
}
