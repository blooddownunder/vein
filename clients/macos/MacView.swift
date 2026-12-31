import AppKit
import SwiftUI

struct MacViewHost: NSViewRepresentable {
    let session: RemoteSession
    let clipboard: MacClipboard
    let leave: () -> Void
    func makeNSView(context: Context) -> MacView { MacView(session, clipboard, leave) }
    func updateNSView(_ v: MacView, context: Context) {}
    static func dismantleNSView(_ v: MacView, coordinator: ()) { v.stop() }
}

/// The guest's screen in a window. Sends the mouse and every key to the guest.
final class MacView: NSView {
    private let session: RemoteSession, clipboard: MacClipboard, leave: () -> Void
    private let renderer = Renderer()
    private var link: CADisplayLink?
    private var monitor: Any?
    private var tap: CFMachPort?
    private var watchers: [NSObjectProtocol] = []
    private var dirty = true
    private var looked = 0.0
    // Keys that wait for the clipboard, so that a paste gets the new one.
    private var waiting: [(UInt16, Bool)] = []
    private var waitEnds = 0.0
    private var cursorPixels = [UInt8](repeating: 0, count: 64 * 64 * 4)
    private var hotSpot = CGPoint.zero
    private var remotePointer: CGPoint?
    private var generation = 0
    private var cursor = NSCursor.arrow
    private var rest = CGPoint.zero

    init(_ s: RemoteSession, _ c: MacClipboard, _ leave: @escaping () -> Void) {
        session = s
        clipboard = c
        self.leave = leave
        super.init(frame: .zero)
        wantsLayer = true
        layerContentsRedrawPolicy = .never
        setAccessibilityIdentifier("remote")
        setAccessibilityLabel("Remote screen")
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .keyUp, .flagsChanged]) { [weak self] e in
            guard let self, self.focused else { return e }
            return self.handle(e.type, e.keyCode, e.modifierFlags.rawValue, e.type != .flagsChanged && e.isARepeat) ? nil : e
        }
    }

    required init?(coder: NSCoder) { fatalError() }

    override func makeBackingLayer() -> CALayer {
        let l = CAMetalLayer()
        l.device = renderer?.device
        l.pixelFormat = .bgra8Unorm
        l.framebufferOnly = true
        l.backgroundColor = .black
        l.isOpaque = true
        return l
    }

    private var metal: CAMetalLayer { layer as! CAMetalLayer }
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        link?.invalidate()
        link = nil
        watchers.forEach(NotificationCenter.default.removeObserver)
        watchers = []
        guard let window else { return }
        window.makeFirstResponder(self)
        let l = displayLink(target: self, selector: #selector(tick))
        l.add(to: .main, forMode: .common)
        link = l
        watchers = [NSWindow.didResignKeyNotification, NSWindow.didBecomeKeyNotification].map { n in
            NotificationCenter.default.addObserver(forName: n, object: window, queue: .main) { [weak self] _ in self?.focusChanged() }
        }
        focusChanged()
    }

    func stop() {
        link?.invalidate()
        link = nil
        if let monitor { NSEvent.removeMonitor(monitor) }
        monitor = nil
        release()
        watchers.forEach(NotificationCenter.default.removeObserver)
        watchers = []
    }

    // MARK: Drawing

    private var guest: CGSize { renderer?.size ?? .zero }
    /// Where the guest's screen is, in points, on whole pixels of the display.
    private var place: CGRect {
        guard guest.width > 0, bounds.width > 0 else { return .zero }
        let s = window?.backingScaleFactor ?? 2, k = min(bounds.width / guest.width, bounds.height / guest.height)
        let w = (guest.width * k * s).rounded() / s, h = (guest.height * k * s).rounded() / s
        return CGRect(x: ((bounds.width - w) / 2 * s).rounded() / s, y: ((bounds.height - h) / 2 * s).rounded() / s, width: w, height: h)
    }

    override func layout() {
        super.layout()
        let s = window?.backingScaleFactor ?? 2
        metal.contentsScale = s
        metal.drawableSize = CGSize(width: bounds.width * s, height: bounds.height * s)
        makeCursor()
        dirty = true
    }

    override func viewDidChangeBackingProperties() {
        super.viewDidChangeBackingProperties()
        needsLayout = true
    }

    @objc private func tick(_ l: CADisplayLink) {
        let wasShowing = session.hasPicture
        session.poll()
        if wasShowing && !session.hasPicture {
            waiting.removeAll()
            renderer?.discardFrame()
            rest = .zero
            window?.invalidateCursorRects(for: self)
        }
        if generation != session.activeGeneration {
            generation = session.activeGeneration
            waiting.removeAll()
            if generation != 0 { clipboard.start() }
            rest = .zero
            remotePointer = nil
            renderer?.reset()
            cursorPixels = [UInt8](repeating: 0, count: cursorPixels.count)
            hotSpot = .zero
            cursor = .arrow
            window?.invalidateCursorRects(for: self)
        }
        guard generation != 0, let c = session.client else { return }
        guard let renderer else { session.displayUnavailable(); return }
        let now = l.timestamp
        let old = renderer.size
        switch session.uploadFrame(at: now, renderer.upload) {
        case .unchanged: break
        case .failed:
            waiting.removeAll()
            renderer.discardFrame()
            window?.invalidateCursorRects(for: self)
            return
        case .uploaded:
            if renderer.size != old { makeCursor() }
            dirty = true
        }
        var hx: Int32 = 0, hy: Int32 = 0, on = false
        if vein_cursor(c, &cursorPixels, &hx, &hy, &on) {
            hotSpot = CGPoint(x: Int(hx), y: Int(hy))
            if !on { cursorPixels = [UInt8](repeating: 0, count: cursorPixels.count) }
            if on { renderer.setCursor(cursorPixels) }
            renderer.cursorVisible = on
            dirty = true
            makeCursor()
        }
        if session.readOnly, vein_cursor_position(c, &hx, &hy) {
            remotePointer = CGPoint(x: Int(hx), y: Int(hy))
            dirty = true
        }
        if !session.readOnly {
            clipboard.receive(c, focused: hasKeys)
            if now - looked > 0.3 {
                looked = now
                if hasKeys { clipboard.send(c, pasting: false) }
                // A guest whose display sleeps sends no picture. Moving the pointer wakes it.
                if session.shown == 0 { vein_pointer(c, 16000, 16000); vein_pointer(c, 16400, 16400) }
            }
            if !waiting.isEmpty, !clipboard.busy(c, now) || now > waitEnds { flush() }
        }
        guard dirty, renderer.size.width > 0 else { return }
        var cursorFrame = CGRect.zero
        if session.readOnly, let p = remotePointer, CGRect(origin: .zero, size: guest).contains(p) {
            let scale = place.width / guest.width, k = max(0.4, scale)
            cursorFrame = CGRect(x: place.minX + p.x * scale - hotSpot.x * k,
                                 y: place.minY + p.y * scale - hotSpot.y * k,
                                 width: 64 * k, height: 64 * k)
        }
        if renderer.draw(metal, bounds: bounds.size, frame: place, cursorFrame: cursorFrame) {
            dirty = false
            session.guestSize = renderer.size
            if !session.hasPicture {
                session.picturePresented()
                clipboard.start()
                window?.invalidateCursorRects(for: self)
            }
        }
    }

    #if DEBUG
    func picture() -> NSImage? {
        let s = window?.backingScaleFactor ?? 2
        return renderer?.picture(CGSize(width: bounds.width * s, height: bounds.height * s), bounds: bounds.size, frame: place).map { NSImage(cgImage: $0, size: bounds.size) }
    }
    #endif

    // MARK: Pointer

    /// The Mac draws the pointer, so it moves without any delay.
    private func makeCursor() {
        guard !session.readOnly else { return }
        let k = guest.width > 0 ? max(0.4, place.width / guest.width) : 0.5
        guard let data = CFDataCreate(nil, cursorPixels, cursorPixels.count), let from = CGDataProvider(data: data),
              let image = CGImage(width: 64, height: 64, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: 256, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                                  bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue),
                                  provider: from, decode: nil, shouldInterpolate: true, intent: .defaultIntent) else { return }
        cursor = NSCursor(image: NSImage(cgImage: image, size: NSSize(width: 64 * k, height: 64 * k)), hotSpot: NSPoint(x: hotSpot.x * k, y: hotSpot.y * k))
        window?.invalidateCursorRects(for: self)
    }

    override func resetCursorRects() { if session.hasPicture && !session.readOnly { addCursorRect(place, cursor: cursor) } }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        trackingAreas.forEach(removeTrackingArea)
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .activeInKeyWindow, .inVisibleRect], owner: self))
    }

    private func move(_ e: NSEvent) {
        let r = place, p = convert(e.locationInWindow, from: nil)
        guard session.canControl, let c = session.client, r.width > 1, r.height > 1 else { return }
        vein_pointer(c, Int32(min(max((p.x - r.minX) / r.width, 0), 1) * 32767), Int32(min(max((p.y - r.minY) / r.height, 0), 1) * 32767))
    }

    private func button(_ e: NSEvent, _ down: Bool) {
        guard !session.readOnly else { return }
        move(e)
        let code: UInt16? = switch e.buttonNumber { case 0: 0x110; case 1: 0x111; case 2: 0x112; case 3: 0x113; case 4: 0x114; default: nil }
        if let code { session.button(code, down) }
    }

    override func mouseMoved(with e: NSEvent) { move(e) }
    override func mouseDragged(with e: NSEvent) { move(e) }
    override func rightMouseDragged(with e: NSEvent) { move(e) }
    override func otherMouseDragged(with e: NSEvent) { move(e) }
    override func mouseDown(with e: NSEvent) { window?.makeFirstResponder(self); button(e, true) }
    override func mouseUp(with e: NSEvent) { button(e, false) }
    override func rightMouseDown(with e: NSEvent) { button(e, true) }
    override func rightMouseUp(with e: NSEvent) { button(e, false) }
    override func otherMouseDown(with e: NSEvent) { button(e, true) }
    override func otherMouseUp(with e: NSEvent) { button(e, false) }

    override func scrollWheel(with e: NSEvent) {
        guard session.canControl, let c = session.client else { return }
        // 120 is one notch of a wheel, and 40 points of a trackpad.
        let k: CGFloat = e.hasPreciseScrollingDeltas ? 3 : 120
        rest.x -= e.scrollingDeltaX * k
        rest.y += e.scrollingDeltaY * k
        let x = Int32(rest.x), y = Int32(rest.y)
        if x != 0 || y != 0 { vein_wheel(c, x, y) }
        rest.x -= CGFloat(x)
        rest.y -= CGFloat(y)
    }

    // MARK: Keys

    private var focused: Bool { Snapshot.prefix != nil || window?.isKeyWindow == true && window?.firstResponder === self && window?.attachedSheet == nil && session.phase == .connected }
    private var hasKeys: Bool { session.canControl && focused }

    private func focusChanged() {
        let on = window?.isKeyWindow == true
        if on { looked = 0; clipboard.start(); grab() } else { release() }
    }

    private func release() {
        waiting = []
        session.releaseAll()
        if let tap {
            CGEvent.tapEnable(tap: tap, enable: false)
            CFMachPortInvalidate(tap)
        }
        tap = nil
    }

    /// Takes keys before macOS does, so that Command + Space and Command + Tab reach the guest. Needs the Accessibility permission.
    private func grab() {
        guard tap == nil, MacSettings.systemKeys, AXIsProcessTrusted() else { return }
        let mask = CGEventMask(1 << CGEventType.keyDown.rawValue | 1 << CGEventType.keyUp.rawValue | 1 << CGEventType.flagsChanged.rawValue)
        tap = CGEvent.tapCreate(tap: .cghidEventTap, place: .headInsertEventTap, options: .defaultTap, eventsOfInterest: mask, callback: { _, type, event, me in
            let v = Unmanaged<MacView>.fromOpaque(me!).takeUnretainedValue(), pass = Unmanaged.passUnretained(event)
            if type == .tapDisabledByTimeout || type == .tapDisabledByUserInput {
                if let t = v.tap { CGEvent.tapEnable(tap: t, enable: true) }
                return pass
            }
            guard v.hasKeys, let kind = NSEvent.EventType(rawValue: UInt(type.rawValue)) else { return pass }
            let code = UInt16(event.getIntegerValueField(.keyboardEventKeycode)), again = event.getIntegerValueField(.keyboardEventAutorepeat) != 0
            return v.handle(kind, code, UInt(event.flags.rawValue), again) ? nil : pass
        }, userInfo: Unmanaged.passUnretained(self).toOpaque())
        if let tap { CFRunLoopAddSource(CFRunLoopGetMain(), CFMachPortCreateRunLoopSource(nil, tap, 0), .commonModes) }
    }

    /// Returns true when the guest took the event.
    private func handle(_ type: NSEvent.EventType, _ code: UInt16, _ flags: UInt, _ again: Bool) -> Bool {
        guard let c = session.client else { return false }
        let f = NSEvent.ModifierFlags(rawValue: flags)
        // Local shortcuts also work while watching a display.
        if type == .keyDown, f.contains(.control), f.contains(.option), code == 3 || code == 12 {
            if again { return true }
            release()
            if code == 3 { window?.toggleFullScreen(nil); grab() } else { leave() }
            return true
        }
        guard session.canControl else { return false }
        if type == .flagsChanged {
            if code == 57 { key(58, true); key(58, false); return true } // Caps Lock
            guard let bit = MacKeys.flag(code), let k = MacKeys.evdev(code) else { return false }
            key(k, flags & bit != 0)
            return true
        }
        guard let k = MacKeys.evdev(code) else { return false }
        if again { return true } // the guest repeats keys itself
        // V or Insert with a modifier is a paste.
        if type == .keyDown, k == 47 || k == 110, !f.intersection([.command, .control, .shift]).isEmpty { clipboard.send(c, pasting: true) }
        key(k, type == .keyDown)
        return true
    }

    private func key(_ code: UInt16, _ down: Bool) {
        guard let c = session.client else { return }
        let now = CACurrentMediaTime()
        if waiting.isEmpty, !clipboard.busy(c, now) { session.key(code, down); return }
        if waiting.isEmpty { waitEnds = now + 2 }
        waiting.append((code, down))
    }

    private func flush() {
        let all = waiting
        waiting = []
        for (code, down) in all { session.key(code, down) }
    }
}

enum MacSettings {
    static var systemKeys: Bool {
        get { UserDefaults.standard.object(forKey: "systemKeys") as? Bool ?? true }
        set { UserDefaults.standard.set(newValue, forKey: "systemKeys") }
    }
}
