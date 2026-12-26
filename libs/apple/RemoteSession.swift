import SwiftUI

enum Sticky { case off, once, locked }
enum PointerMode: String { case trackpad, touch }

/// One connection: its client, the modifier keys on screen, and typing.
final class RemoteSession: ObservableObject {
    enum Phase: Equatable { case connecting, connected, failed, lost, noKey }

    let connection: Connection
    let layout: Layout?
    @Published private(set) var phase = Phase.connecting
    @Published private(set) var sticky: [Mod: Sticky] = [:]
    @Published var keyboardShown = false
    @Published var twoFingerWheel = false
    @Published var bandwidthHud = UserDefaults.standard.bool(forKey: "hud.bandwidth") { didSet { UserDefaults.standard.set(bandwidthHud, forKey: "hud.bandwidth") } }
    @Published var pictureHud = UserDefaults.standard.bool(forKey: "hud.picture") { didSet { UserDefaults.standard.set(pictureHud, forKey: "hud.picture") } }
    @Published var soundOn = UserDefaults.standard.object(forKey: "sound") as? Bool ?? true { didSet { UserDefaults.standard.set(soundOn, forKey: "sound"); syncSound() } }
    let hud = HudModel()
    private let player = SoundPlayer()
    private var playing = false
    /// The Mac app shares its clipboard. iOS would ask each time, so the iPhone app has a paste button.
    private let clipboard: Bool
    var shown = 0 // pictures drawn
    var guestSize: CGSize?
    @Published var pointerMode = PointerMode(rawValue: UserDefaults.standard.string(forKey: "pointer") ?? "") ?? .trackpad {
        didSet { UserDefaults.standard.set(pointerMode.rawValue, forKey: "pointer") }
    }
    @Published var zoomed = false
    @Published var hasPicture = false
    @Published private(set) var pasting = false // a paste long enough to want a way out
    var toggleZoom: () -> Void = {}

    private(set) var client: OpaquePointer?
    private var held: Set<UInt16> = []
    private var queue: [(UInt16, Bool)] = []
    private var draining = false

    init(_ c: Connection, clipboard: Bool = false) {
        self.clipboard = clipboard
        connection = c
        layout = Layout.named(c.layout)
    }

    deinit { player.stop(); if let client { vein_close(client) } }

    private func syncSound() {
        let want = soundOn && phase == .connected && client != nil
        guard want != playing else { return }
        playing = want
        if want, let client { player.start(client) } else { player.stop() }
    }

    func open() {
        close()
        guard let key = KeyStore.get(connection.id) else { phase = .noKey; return }
        phase = .connecting
        hasPicture = false
        hud.reset()
        client = vein_open(connection.host, UInt16(clamping: connection.port), key, true, clipboard)
    }

    func close() {
        releaseAll()
        player.stop() // it reads from the client
        playing = false
        if let client { vein_close(client) }
        client = nil
    }

    /// Called on every screen refresh.
    func poll() {
        guard let client else { return }
        let next: Phase = switch vein_state(client) {
        case VEIN_CONNECTED: .connected
        case VEIN_FAILED: .failed
        case VEIN_LOST: .lost
        default: .connecting
        }
        if next != phase { phase = next; syncSound() }
        if bandwidthHud || pictureHud, phase == .connected { hud.sample(vein_stats(client), shown: shown, at: CACurrentMediaTime()) }
    }

    // MARK: Keys

    func key(_ code: UInt16, _ down: Bool) {
        guard let client else { return }
        if down { held.insert(code) } else { held.remove(code) }
        vein_key(client, code, down)
    }

    private var onceMods: [Mod] { Mod.allCases.filter { sticky[$0] == .once } }

    /// A key on the bar: held while the finger is down, so the guest repeats it.
    func barKey(_ code: UInt16, _ down: Bool) {
        if down {
            onceMods.forEach { key($0.rawValue, true) }
            key(code, true)
        } else {
            key(code, false)
            clearOnce()
        }
    }

    private func clearOnce() {
        for m in onceMods {
            if held.contains(m.rawValue) { key(m.rawValue, false) }
            sticky[m] = .off
        }
    }

    /// Off, then for one key, then locked down, then off.
    func tapModifier(_ m: Mod) {
        switch sticky[m] ?? .off {
        case .off: sticky[m] = .once
        case .once: sticky[m] = .locked; key(m.rawValue, true)
        case .locked: sticky[m] = .off; key(m.rawValue, false)
        }
    }

    func send(_ s: Shortcut) {
        chord(s.code, s.modifiers)
        drain()
    }

    func type(_ text: String) {
        for scalar in text.precomposedStringWithCanonicalMapping.unicodeScalars {
            // Joiners and variation selectors mean nothing on their own.
            if scalar.value == 0x200d || (0xfe00...0xfe0f).contains(scalar.value) { continue }
            if let strokes = layout?.strokes(for: scalar) {
                for s in strokes {
                    // A pending Ctrl, Alt or Super applies to a plain key, not to a compose sequence.
                    chord(s.code, (s.mods & 1 != 0 ? [.shift] : []) + (s.mods & 2 != 0 ? [.altGr] : []), pending: strokes.count == 1)
                }
            } else {
                unicode(scalar)
            }
        }
        drain()
    }

    /// Types this iPhone's clipboard. The guest has no clipboard link, and this also works on its lock screen.
    func paste(_ text: String) {
        var t = text.replacingOccurrences(of: "\r\n", with: "\n")
        // A copied command must not run before you have looked at it.
        while t.last?.isNewline == true { t.removeLast() }
        guard !t.isEmpty, phase == .connected else { return }
        releaseModifiers()
        type(t)
        pasting = queue.count > 600
    }

    func cancelPaste() {
        queue = []
        pasting = false
        releaseModifiers()
    }

    private func releaseModifiers() {
        for m in Mod.allCases where held.contains(m.rawValue) { key(m.rawValue, false) }
        sticky = [:]
    }

    func tap(_ code: UInt16) {
        chord(code, [])
        drain()
    }

    /// Omarchy's input method takes any character as Ctrl+Shift+U, hex digits, Return.
    private func unicode(_ c: Unicode.Scalar) {
        guard c.value > 0x7f, let u = layout?.strokes(for: "u")?.first else { return }
        chord(u.code, [.ctrl, .shift], pending: false)
        for d in String(c.value, radix: 16).unicodeScalars {
            for s in layout?.strokes(for: d) ?? [] { chord(s.code, s.mods & 1 != 0 ? [.shift] : [], pending: false) }
        }
        chord(28, [], pending: false)
    }

    private func chord(_ code: UInt16, _ mods: [Mod], pending: Bool = true) {
        var m = mods
        if pending {
            m += onceMods.filter { !m.contains($0) }
            onceMods.forEach { sticky[$0] = .off }
        }
        let press = m.filter { sticky[$0] != .locked }
        queue += press.map { ($0.rawValue, true) }
        queue += [(code, true), (code, false)]
        queue += press.reversed().map { ($0.rawValue, false) }
    }

    /// The first key goes at once and the rest are paced. A Linux input device keeps 64 events for its reader
    /// and throws away the overflow, so this rate leaves the guest about 90 ms of being busy without losing a key.
    private func drain() {
        guard !draining else { return }
        let n = min(queue.count, 4)
        guard n > 0 else {
            if pasting { pasting = false }
            return
        }
        for (code, down) in queue[..<n] { key(code, down) }
        queue.removeFirst(n)
        draining = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.012) { [weak self] in
            self?.draining = false
            self?.drain()
        }
    }

    func releaseAll() {
        queue = []
        if pasting { pasting = false }
        for c in held { if let client { vein_key(client, c, false) } }
        held = []
        sticky = [:]
    }
}
