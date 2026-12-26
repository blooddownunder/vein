import Foundation
#if os(iOS)
import UIKit
#endif

/// A key press: Linux evdev code, with Shift (1) and AltGr (2).
struct Stroke { let code: UInt16; let mods: UInt8 }

enum Mod: UInt16, CaseIterable, Hashable {
    case ctrl = 29, alt = 56, shift = 42, meta = 125, altGr = 100
}

/// How to type each character on a keyboard layout. tools/keymap/gen.c makes keys.json from the guest's own XKB data.
struct Layout: Identifiable, Hashable {
    let id: String
    let name: String
    fileprivate let keys: [UInt32: [Stroke]]

    static func == (a: Layout, b: Layout) -> Bool { a.id == b.id }
    func hash(into h: inout Hasher) { h.combine(id) }

    static let all: [Layout] = {
        struct Raw: Decodable { let name: String; let keys: [String: [[UInt16]]] }
        guard let url = Bundle.main.url(forResource: "keys", withExtension: "json"), let data = try? Data(contentsOf: url),
              let raw = try? JSONDecoder().decode([String: Raw].self, from: data) else { return [] }
        return raw.map { id, r in
            var keys: [UInt32: [Stroke]] = [:]
            for (k, v) in r.keys { if let c = UInt32(k) { keys[c] = v.map { Stroke(code: $0[0], mods: UInt8($0[1])) } } }
            return Layout(id: id, name: r.name, keys: keys)
        }.sorted { ($0.id == "us" ? "" : $0.name) < ($1.id == "us" ? "" : $1.name) }
    }()

    static func named(_ id: String) -> Layout? { all.first { $0.id == id } ?? all.first }

    func strokes(for c: Unicode.Scalar) -> [Stroke]? {
        switch c {
        case " ", "\u{a0}": return [Stroke(code: 57, mods: 0)]
        case "\n", "\r": return [Stroke(code: 28, mods: 0)]
        case "\t": return [Stroke(code: 15, mods: 0)]
        default: return keys[c.value]
        }
    }
}

struct Shortcut: Decodable, Identifiable, Hashable {
    let title: String
    let mods: [String]
    let code: UInt16
    let key: String
    var id: String { label + title }
    var modifiers: [Mod] { mods.compactMap { ["super": .meta, "ctrl": .ctrl, "alt": .alt, "shift": .shift][$0] } }
    var label: String { (mods.map(\.capitalized) + [key]).joined(separator: " + ") }

    static let all: [Shortcut] = {
        guard let url = Bundle.main.url(forResource: "shortcuts", withExtension: "json"), let d = try? Data(contentsOf: url) else { return [] }
        return (try? JSONDecoder().decode([Shortcut].self, from: d)) ?? []
    }()
    /// The ones that menus offer first.
    static let pinned: [[Shortcut]] = [
        ["Omarchy menu", "Apps", "Keybindings"],
        ["Terminal", "Browser", "File manager"],
        ["Next workspace", "Previous workspace", "Full screen", "Close window"],
        ["Universal copy", "Universal paste", "Clipboard manager", "System menu"],
    ].map { $0.compactMap(find) }
    static func find(_ title: String) -> Shortcut? { all.first { $0.title == title } }
}

#if os(iOS)
/// USB HID usage, which UIKey reports, to evdev. The same table as libs/common/keymap.h.
enum HID {
    private static let map: [Int: UInt16] = {
        var m: [Int: UInt16] = [:]
        func put(_ at: Int, _ v: [UInt16]) { for (i, c) in v.enumerated() { m[at + i] = c } }
        put(4, [30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50, 49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44])
        put(30, [2, 3, 4, 5, 6, 7, 8, 9, 10, 11])
        put(40, [28, 1, 14, 15, 57, 12, 13, 26, 27, 43, 43, 39, 40, 41, 51, 52, 53, 58])
        put(58, [59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88])
        put(70, [99, 70, 119, 110, 102, 104, 111, 107, 109, 106, 105, 108, 103])
        put(83, [69, 98, 55, 74, 78, 96, 79, 80, 81, 75, 76, 77, 71, 72, 73, 82, 83, 86, 127, 116, 117])
        put(104, [183, 184, 185, 186, 187, 188, 189, 190, 191, 192, 193, 194])
        put(127, [113, 115, 114])
        put(224, [29, 42, 56, 125, 97, 54, 100, 126])
        return m
    }()
    static func evdev(_ u: UIKeyboardHIDUsage) -> UInt16? { map[u.rawValue] }
}
#endif
