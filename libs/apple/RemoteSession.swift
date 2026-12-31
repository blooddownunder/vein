import Foundation
#if canImport(Combine)
import Combine
import QuartzCore
#endif

enum Sticky { case off, once, locked }
enum PointerMode: String { case trackpad, touch }

/// One connection: its client, the modifier keys on screen, and typing.
final class RemoteSession: ObservableObject {
    enum Phase: Equatable { case connecting, connected, failed, lost, noKey, busy, moved, revoked, full, incompatible }

    @Published private(set) var connection: Connection
    private let store: ConnectionStore
    private(set) var layout: Layout?
    @Published private(set) var phase = Phase.connecting
    @Published private(set) var readOnly = false
    @Published private(set) var serverVersion = ""
    @Published private(set) var retry = 0
    @Published private(set) var diagnosis = ""
    private var pending: [UInt8]?
    private var watching = false
    var canRequestControl: Bool { phase == .connected && client != nil && readOnly && watching && connection.viewOnly != true }
    private var reconnect: DispatchWorkItem?
    private var recovering = false
    private var slotExpires = 0.0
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
    private(set) var shown = 0 // pictures uploaded
    private var retryUploadAt = 0.0
    var guestSize: CGSize?
    @Published var pointerMode = PointerMode(rawValue: UserDefaults.standard.string(forKey: "pointer") ?? "") ?? .trackpad {
        didSet { UserDefaults.standard.set(pointerMode.rawValue, forKey: "pointer") }
    }
    @Published var zoomed = false
    @Published private(set) var hasPicture = false
    var canControl: Bool { phase == .connected && hasPicture && !readOnly && client != nil }
    @Published private(set) var pasting = false // a paste long enough to want a way out
    var toggleZoom: () -> Void = {}

    private(set) var client: OpaquePointer?
    private(set) var generation = 0
    /// Zero tells the view to release the previous session's textures and
    /// pointer, even if the window stays open on an error or busy screen.
    var activeGeneration: Int { phase == .connected && client != nil ? generation : 0 }
    private var held: Set<UInt16> = []
    private var buttons: Set<UInt16> = []
    private var queue: [(UInt16, Bool)] = []
    private var draining = false

    init(_ c: Connection, store: ConnectionStore, clipboard: Bool = false) {
        self.clipboard = clipboard
        self.store = store
        connection = c
        layout = Layout.named(c.layout)
    }

    deinit { reconnect?.cancel(); player.stop(); if let client { vein_close(client) } }

    /// An open Mac window owns this object across edits to its saved row.
    /// Stop before any retry can use a new key with an old address.
    func refresh() -> Bool {
        guard let current = store.list.first(where: { $0.id == connection.id }),
              current.sameAccess(as: connection) else { close(); return false }
        if connection != current {
            if connection.layout != current.layout { layout = Layout.named(current.layout) }
            connection = current
        }
        return true
    }

    private func syncSound() {
        let want = soundOn && phase == .connected && client != nil
        guard want != playing else { return }
        playing = want
        if want, let client { player.start(client) } else { player.stop() }
    }

    func open(_ intent: VeinIntent = VEIN_CONNECT) {
        watching = intent == VEIN_WATCH || connection.viewOnly == true
        recovering = false
        retry = 0
        connect(watching ? VEIN_WATCH : intent)
    }

    func resume() {
        if phase == .connected || phase == .connecting || phase == .lost || (phase == .failed && retry > 0) {
            let interrupted = phase == .connected || recovering
            open(watching || readOnly ? VEIN_WATCH : VEIN_CONNECT)
            recovering = interrupted
        }
    }

    private func connect(_ intent: VeinIntent) {
        close()
        guard refresh(), let value = KeyStore.value(connection.id) else { phase = .noKey; return }
        phase = .connecting
        pending = value.count == 64 || connection.replacing != nil ? value : nil
        generation += 1
        diagnosis = ""
        serverVersion = ""
        readOnly = intent == VEIN_WATCH
        shown = 0
        retryUploadAt = 0
        hud.reset()
        client = value.withUnsafeBufferPointer { bytes in
            vein_open_device(connection.host, UInt16(clamping: connection.port), bytes.baseAddress,
                             bytes.count == 64 ? bytes.baseAddress?.advanced(by: 32) : nil, intent, true, clipboard && !readOnly)
        }
        if client == nil { phase = .failed; diagnosis = "Check the address and UDP port." }
    }

    private func discardPicture() {
        releaseAll()
        hasPicture = false
        keyboardShown = false
        guestSize = nil
    }

    enum FrameUpdate { case unchanged, uploaded, failed }

    /// Only consume a frame after the renderer has copied it. If Metal is
    /// short of memory, avoid reallocating a full desktop on every refresh.
    func uploadFrame(at now: Double, _ upload: (VeinFrame) -> Bool) -> FrameUpdate {
        guard phase == .connected, let client, now >= retryUploadAt else { return .unchanged }
        var frame = VeinFrame()
        guard vein_frame_begin(client, &frame) else { return .unchanged }
        guard upload(frame) else {
            vein_frame_retry(client)
            retryUploadAt = now + 0.5
            displayUnavailable()
            return .failed
        }
        vein_frame_end(client)
        retryUploadAt = 0
        shown += 1
        return .uploaded
    }

    /// Decoding is only the first step. Wait for a drawable before enabling
    /// input, including when a static desktop sends no further updates.
    func picturePresented() {
        guard !hasPicture, shown > 0, retryUploadAt == 0, phase == .connected,
              let client, vein_has_picture(client) else { return }
        if !diagnosis.isEmpty { diagnosis = "" }
        hasPicture = true
    }

    func displayUnavailable() {
        guard phase == .connected, client != nil else { return }
        if hasPicture { discardPicture() }
        if diagnosis.isEmpty {
            diagnosis = "This device couldn’t draw the remote screen. Check Metal support or try a lower display resolution."
        }
    }

    func close() {
        reconnect?.cancel()
        reconnect = nil
        pending = nil
        if client != nil && phase == .connected { slotExpires = CACurrentMediaTime() + 5.25 }
        discardPicture()
        player.stop() // it reads from the client
        playing = false
        if let client { vein_close(client) }
        client = nil
    }

    private func retryConnection(after delay: TimeInterval) {
        retry += 1
        let work = DispatchWorkItem { [weak self] in
            guard let self, self.reconnect != nil else { return }
            self.connect(self.watching || self.readOnly ? VEIN_WATCH : VEIN_CONNECT)
        }
        reconnect = work
        DispatchQueue.main.asyncAfter(deadline: .now() + delay, execute: work)
    }

    /// Called on every screen refresh.
    func poll() {
        guard let client else { return }
        if hasPicture && !vein_has_picture(client) {
            // A new resolution may take time to arrive. Don't type into the
            // old picture or continue a drag while the new one is blank.
            discardPicture()
        }
        let next: Phase = switch vein_state(client) {
        case VEIN_CONNECTED: .connected
        case VEIN_FAILED: .failed
        case VEIN_LOST: .lost
        case VEIN_BUSY: .busy
        case VEIN_FULL: .full
        case VEIN_MOVED: .moved
        case VEIN_REVOKED: .revoked
        case VEIN_INCOMPATIBLE: .incompatible
        default: .connecting
        }
        // The receiver sets claimed before publishing its access result.
        // Read in that order's reverse so a busy or full response cannot
        // arrive between the two reads and lose the final confirmation.
        if let pending, vein_claimed(client) {
            store.confirmed(connection, value: pending)
            self.pending = nil
        }
        if next != phase {
            // The other device may have taken control in the middle of a
            // gesture or a paced paste. End both even if this window stays open.
            if phase == .connected { discardPicture() }
            // A network change or suspension can drop every goodbye. Give
            // the old controller or viewer slot five seconds to expire.
            // A manual connection should always show a real choice at once.
            if next == .lost && phase == .connected { slotExpires = CACurrentMediaTime() + 5.25 }
            let remaining = slotExpires - CACurrentMediaTime()
            let delays: [TimeInterval] = [1, 3, 8]
            let waitForSlot = recovering && remaining > 0 && retry < delays.count && (next == .busy || next == .full)
            if waitForSlot {
                diagnosis = "Waiting for the previous session to end."
                retryConnection(after: remaining)
            } else if next != .failed && next != .lost {
                retry = 0
                recovering = false
            }
            if next == .connected {
                readOnly = vein_read_only(client)
                if readOnly { keyboardShown = false }
                var version = [CChar](repeating: 0, count: 17)
                vein_server_version(client, &version, version.count)
                serverVersion = String(cString: version)
            }
            if next == .lost { recovering = true }
            if next == .failed || next == .lost {
                diagnosis = switch vein_problem(client) {
                case VEIN_ADDRESS: "The host name did not resolve. Try its LAN address."
                case VEIN_NETWORK: "No network route. Allow Local Network access and check Wi-Fi."
                case VEIN_UNVERIFIED: "Couldn’t verify the server. Check its address and pair again."
                default: pending?.count == 64 ? "Invitation expired or already used? Create a fresh code and connect within five minutes." :
                    "Check UDP \(connection.port) and the saved pairing. A revoked device receives no answer."
                }
                if recovering, retry < delays.count {
                    retryConnection(after: delays[retry])
                } else { retry = 0 }
            }
            phase = waitForSlot ? .lost : next
            syncSound()
            if next != .connected && next != .connecting {
                // Retain the result for the window, but let the receive
                // thread free its frame buffers and socket now. A scheduled
                // reconnect gets a new client and re-reads the saved row.
                vein_close(client)
                self.client = nil
                pending = nil
                return
            }
        }
        if bandwidthHud || pictureHud, phase == .connected { hud.sample(vein_stats(client), shown: shown, at: CACurrentMediaTime()) }
    }

    // MARK: Keys

    func key(_ code: UInt16, _ down: Bool) {
        guard canControl, let client else { return }
        if down { held.insert(code) } else { held.remove(code) }
        vein_key(client, code, down)
    }

    func button(_ code: UInt16, _ down: Bool) {
        guard canControl, let client else { return }
        if down { buttons.insert(code) } else { buttons.remove(code) }
        vein_button(client, code, down)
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
        guard canControl else { return }
        switch sticky[m] ?? .off {
        case .off: sticky[m] = .once
        case .once: sticky[m] = .locked; key(m.rawValue, true)
        case .locked: sticky[m] = .off; key(m.rawValue, false)
        }
    }

    func send(_ s: Shortcut) {
        guard canControl else { return }
        chord(s.code, s.modifiers)
        drain()
    }

    func type(_ text: String) {
        guard canControl else { return }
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
        guard !t.isEmpty, canControl else { return }
        releaseModifiers()
        type(t)
        pasting = queue.count > 600
    }

    func cancelPaste() {
        // The paced queue can stop between pressing a character and its
        // release, for example after a Ctrl+Shift+U compose sequence.
        releaseAll()
    }

    private func releaseModifiers() {
        for m in Mod.allCases where held.contains(m.rawValue) { key(m.rawValue, false) }
        sticky = [:]
    }

    func tap(_ code: UInt16) {
        guard canControl else { return }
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
        for b in buttons { if let client { vein_button(client, b, false) } }
        held = []
        buttons = []
        sticky = [:]
    }
}
