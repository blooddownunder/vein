import SwiftUI

/// Debug builds only: VEIN_SNAP=PREFIX pastes and copies on a private clipboard and saves pictures of the window, all without taking focus.
enum Snapshot {
    #if DEBUG
    static let prefix = ProcessInfo.processInfo.environment["VEIN_SNAP"]
    #else
    static let prefix: String? = nil
    #endif

    static func start(_ session: RemoteSession, _ window: @escaping () -> NSWindow?) {
        #if DEBUG
        guard let prefix else { return }
        Task { @MainActor in
            func wait(_ s: Double) async { try? await Task.sleep(for: .seconds(s)) }
            @MainActor func post(_ code: UInt16, _ down: Bool, _ flags: UInt) {
                guard let n = window()?.windowNumber else { return }
                let isMod = MacKeys.flag(code) != nil
                if let e = NSEvent.keyEvent(with: isMod ? .flagsChanged : down ? .keyDown : .keyUp, location: .zero, modifierFlags: .init(rawValue: flags), timestamp: ProcessInfo.processInfo.systemUptime,
                                            windowNumber: n, context: nil, characters: "", charactersIgnoringModifiers: "", isARepeat: false, keyCode: code) { NSApp.postEvent(e, atStart: false) }
            }
            while session.phase != .connected || !session.hasPicture { await wait(0.2) }
            await wait(3)
            save(window(), prefix + "-1.png")
            MacClipboard.board.clearContents()
            MacClipboard.board.setString("pasted from the Mac – žćčđ 漢字\n", forType: .string)
            let cmd = NSEvent.ModifierFlags.command.rawValue
            post(55, true, cmd | 0x8); post(9, true, cmd | 0x8); post(9, false, cmd | 0x8); post(55, false, 0)
            await wait(6)
            save(window(), prefix + "-2.png")
            try? (MacClipboard.board.string(forType: .string) ?? "nothing").write(toFile: prefix + "-clip.txt", atomically: true, encoding: .utf8)
            let s = session.client.map(vein_stats)
            try? "sound \(s?.sound_ms ?? 0) ms, stalls \(s?.stalls ?? 0), pictures \(session.shown)".write(toFile: prefix + "-stats.txt", atomically: true, encoding: .utf8)
            NSApp.terminate(nil)
        }
        #endif
    }

    #if DEBUG
    @_silgen_name("CGWindowListCreateImage") private static func grab(_ r: CGRect, _ list: UInt32, _ id: UInt32, _ how: UInt32) -> Unmanaged<CGImage>?

    /// VEIN_LOOK=PREFIX: photographs all of the app's windows, as they are on the display, every 0.7 seconds.
    static func look() {
        guard let prefix = ProcessInfo.processInfo.environment["VEIN_LOOK"] else { return }
        Task { @MainActor in
            for n in 0..<24 {
                try? await Task.sleep(for: .seconds(0.7))
                for w in NSApp.windows where w.isVisible && w.frame.width > 200 {
                    guard let i = grab(.null, 8, UInt32(w.windowNumber), 1)?.takeRetainedValue() else { continue }
                    try? NSBitmapImageRep(cgImage: i).representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: "\(prefix)-\(w.windowNumber)-\(String(format: "%02d", n)).png"))
                }
            }
            NSApp.terminate(nil)
        }
    }

    /// The window's own drawing, with the Metal layer's picture put under it.
    @MainActor private static func save(_ window: NSWindow?, _ path: String) {
        guard let view = window?.contentView, let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { return }
        view.cacheDisplay(in: view.bounds, to: rep)
        func find(_ v: NSView) -> MacView? { (v as? MacView) ?? v.subviews.lazy.compactMap(find).first }
        let out = NSImage(size: view.bounds.size)
        out.lockFocus()
        NSColor.black.setFill()
        view.bounds.fill()
        if let m = find(view), let i = m.picture() { i.draw(in: view.convert(m.bounds, from: m)) }
        // The black behind the guest's picture must not cover it.
        rep.draw(in: view.bounds, from: .zero, operation: .screen, fraction: 1, respectFlipped: false, hints: nil)
        out.unlockFocus()
        if let t = out.tiffRepresentation, let p = NSBitmapImageRep(data: t)?.representation(using: .png, properties: [:]) { try? p.write(to: URL(fileURLWithPath: path)) }
    }
    #endif
}
