import AppKit

/// Keeps this Mac's clipboard and the guest's the same while the guest's window is in front.
final class MacClipboard {
    /// Tests use one of their own.
    static let board = Snapshot.prefix == nil ? NSPasteboard.general : NSPasteboard(name: .init("vein-test"))
    private let board = MacClipboard.board
    private var seen = -1
    private var sent = -1
    private var settled = 0.0
    var on: Bool {
        get { UserDefaults.standard.object(forKey: "clipboard") as? Bool ?? true }
        set { UserDefaults.standard.set(newValue, forKey: "clipboard"); start() }
    }

    // Anything copied before opening this display (often the pairing link)
    // stays on the Mac unless the person explicitly chooses Paste.
    func start() {
        seen = board.changeCount
        sent = -1
        settled = 0
    }

    /// macOS can ask before an app reads what another app copied. Then read only when you paste.
    var asks: Bool {
        if #available(macOS 15.4, *) { return board.accessBehavior == .ask }
        return false
    }

    /// True while the guest is still receiving the clipboard.
    func busy(_ c: OpaquePointer, _ now: Double) -> Bool {
        if vein_clip_busy(c) { settled = now + 0.08 } // the guest's desktop needs a moment more
        return now < settled
    }

    func send(_ c: OpaquePointer, pasting: Bool) {
        guard on, board.changeCount != sent, pasting || (board.changeCount != seen && !asks) else { return }
        seen = board.changeCount
        let types = board.types ?? []
        // Password managers mark what other apps must not keep.
        if types.contains(where: { ["org.nspasteboard.ConcealedType", "org.nspasteboard.TransientType"].contains($0.rawValue) }) && !pasting { return }
        if let t = board.string(forType: .string), !t.isEmpty {
            if !pasting && t.trimmingCharacters(in: .whitespacesAndNewlines).lowercased().hasPrefix("vein://") { return }
            let d = Array(t.utf8)
            vein_clip_send(c, 1, d, d.count)
            sent = seen
        } else if let png = board.data(forType: .png) ?? board.data(forType: .tiff).flatMap({ NSBitmapImageRep(data: $0)?.representation(using: .png, properties: [:]) }) {
            png.withUnsafeBytes { vein_clip_send(c, 2, $0.bindMemory(to: UInt8.self).baseAddress, png.count) }
            sent = seen
        }
    }

    func receive(_ c: OpaquePointer, focused: Bool) {
        var kind: UInt32 = 0, data: UnsafeMutablePointer<UInt8>?, n = 0
        guard vein_clip_take(c, &kind, &data, &n), let data else { return }
        let d = Data(bytesNoCopy: data, count: n, deallocator: .free)
        guard on, focused, kind == 1 || kind == 2 else { return }
        board.clearContents()
        if kind == 1 { board.setString(String(decoding: d, as: UTF8.self), forType: .string) } else { board.setData(d, forType: .png) }
        seen = board.changeCount
        sent = seen
    }
}
