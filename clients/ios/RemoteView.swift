import SwiftUI
import UIKit

struct RemoteViewHost: UIViewRepresentable {
    @ObservedObject var session: RemoteSession
    func makeUIView(context: Context) -> RemoteView { RemoteView(session) }
    func updateUIView(_ v: RemoteView, context: Context) { v.syncKeyboard() }
    static func dismantleUIView(_ v: RemoteView, coordinator: ()) { v.stop() }
}

/// The guest's screen: draws it, zooms and pans it, and turns touches and keys into guest input.
final class RemoteView: UIView, UIKeyInput, UIGestureRecognizerDelegate {
    private static let left: UInt16 = 0x110, right: UInt16 = 0x111, middle: UInt16 = 0x112
    private let session: RemoteSession
    private let renderer = Renderer()
    private var link: CADisplayLink?
    private var dirty = true

    // View: guest pixels to points.
    private var zoom: CGFloat = 1 // 1 fits the whole screen
    private var origin = CGPoint.zero
    private var keyboardHeight: CGFloat = 0
    // Pointer, in guest pixels.
    private var pointer = CGPoint(x: -1, y: -1)
    private var hostPosition = false
    private var generation = 0

    private lazy var bar = KeyBar(session)
    private let noKeyboard = UIView()

    override class var layerClass: AnyClass { CAMetalLayer.self }
    private var metal: CAMetalLayer { layer as! CAMetalLayer }

    init(_ s: RemoteSession) {
        session = s
        super.init(frame: .zero)
        backgroundColor = .black
        isMultipleTouchEnabled = true
        isAccessibilityElement = true
        accessibilityIdentifier = "remote"
        accessibilityLabel = "Remote screen"
        accessibilityTraits = .allowsDirectInteraction
        metal.device = renderer?.device
        metal.pixelFormat = .bgra8Unorm
        metal.framebufferOnly = true
        metal.maximumDrawableCount = 3
        session.toggleZoom = { [weak self] in self?.toggleZoom() }
        addGestures()
        NotificationCenter.default.addObserver(self, selector: #selector(keyboardMoved), name: UIResponder.keyboardWillChangeFrameNotification, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(resigning), name: UIApplication.willResignActiveNotification, object: nil)
        let l = CADisplayLink(target: self, selector: #selector(tick))
        l.preferredFrameRateRange = CAFrameRateRange(minimum: 60, maximum: 120, preferred: 120)
        l.add(to: .main, forMode: .common)
        link = l
    }

    required init?(coder: NSCoder) { fatalError() }

    func stop() {
        link?.invalidate()
        link = nil
        NotificationCenter.default.removeObserver(self)
    }

    override func didMoveToWindow() {
        super.didMoveToWindow()
        if window != nil { becomeFirstResponder() }
    }

    override func layoutSubviews() {
        super.layoutSubviews()
        let s = window?.screen.nativeScale ?? 3
        metal.contentsScale = s
        metal.drawableSize = CGSize(width: bounds.width * s, height: bounds.height * s)
        settle()
        if zoom > 1 && !session.readOnly { follow() }
    }

    @objc private func resigning() { session.releaseAll(); dragging = false }

    // MARK: Drawing

    private var cursorPixels = [UInt8](repeating: 0, count: 64 * 64 * 4)

    @objc private func tick(_ l: CADisplayLink) {
        let wasShowing = session.hasPicture
        session.poll()
        if generation != session.activeGeneration {
            generation = session.activeGeneration
            renderer?.reset()
            hostPosition = false
            pointer = CGPoint(x: -1, y: -1)
            wheelRest = .zero
            fling = nil
            dragging = false
            tapEnded = -1
        } else if wasShowing && !session.hasPicture {
            renderer?.discardFrame()
        }
        guard generation != 0, let c = session.client else { return }
        guard let renderer else { session.displayUnavailable(); return }
        if session.hasPicture { glide(l.targetTimestamp - l.timestamp) }
        else { dragging = false; fling = nil; tapEnded = -1 }
        wake(c, l.timestamp)
        let old = renderer.size
        switch session.uploadFrame(at: l.timestamp, renderer.upload) {
        case .unchanged: break
        case .failed:
            renderer.discardFrame()
            return
        case .uploaded:
            if renderer.size != old {
                settle()
                if !session.readOnly && !CGRect(origin: .zero, size: guest).contains(pointer) {
                    pointer = CGPoint(x: guest.width / 2, y: guest.height / 2)
                }
            }
            dirty = true
        }
        var hx: Int32 = 0, hy: Int32 = 0, on = false
        if vein_cursor(c, &cursorPixels, &hx, &hy, &on) {
            if on { renderer.setCursor(cursorPixels); renderer.hot = CGPoint(x: Int(hx), y: Int(hy)) }
            renderer.cursorVisible = on
            dirty = true
        }
        if session.readOnly, vein_cursor_position(c, &hx, &hy) {
            hostPosition = true
            pointer = CGPoint(x: Int(hx), y: Int(hy))
            dirty = true
        }
        guard dirty, renderer.size.width > 0 else { return }
        let k = max(scale, 0.55) // keeps the pointer visible when the screen is small
        let p = CGPoint(x: origin.x + pointer.x * scale, y: origin.y + pointer.y * scale)
        let visible = !session.readOnly || (hostPosition && CGRect(origin: .zero, size: guest).contains(pointer))
        if renderer.draw(metal, bounds: bounds.size,
                         frame: CGRect(x: origin.x, y: origin.y, width: renderer.size.width * scale, height: renderer.size.height * scale),
                         cursorFrame: visible ? CGRect(x: p.x - renderer.hot.x * k, y: p.y - renderer.hot.y * k, width: 64 * k, height: 64 * k) : .zero) {
            dirty = false
            session.picturePresented()
        }
    }

    /// A guest whose display sleeps sends no picture. Moving the pointer wakes it.
    private var woke = 0.0
    private func wake(_ c: OpaquePointer, _ now: Double) {
        guard session.phase == .connected, !session.readOnly, session.shown == 0, now - woke > 0.5 else { return }
        woke = now
        vein_pointer(c, 16000, 16000)
        vein_pointer(c, 16400, 16400)
    }

    // MARK: Zoom and pan

    private var guest: CGSize { renderer?.size ?? .zero }
    /// The part of the view that the keyboard leaves free.
    private var area: CGRect { CGRect(x: 0, y: 0, width: bounds.width, height: max(80, bounds.height - keyboardHeight)) }
    private var fit: CGFloat { guest.width > 0 ? min(area.width / guest.width, area.height / guest.height) : 1 }
    private var fill: CGFloat { guest.width > 0 ? max(area.width / guest.width, area.height / guest.height) / fit : 1 }
    private var scale: CGFloat { fit * zoom }

    /// Keeps the screen in view: centred when it is smaller than the view, otherwise no further than its edges.
    private func settle() {
        guard guest.width > 0, bounds.width > 0 else { return }
        zoom = min(max(zoom, 1), 10)
        let w = guest.width * scale, h = guest.height * scale, a = area, i = safeAreaInsets
        func hold(_ v: CGFloat, _ size: CGFloat, _ lo: CGFloat, _ hi: CGFloat, _ before: CGFloat, _ after: CGFloat) -> CGFloat {
            // A little slack, so the notch and the home bar never hide an edge.
            size <= hi - lo + 0.5 ? (lo + hi - size) / 2 : min(lo + before, max(hi - after - size, v))
        }
        origin.x = hold(origin.x, w, a.minX, a.maxX, i.left, i.right)
        origin.y = hold(origin.y, h, a.minY, a.maxY, i.top, keyboardHeight > 0 ? 0 : i.bottom)
        let z = zoom > 1.01
        if session.zoomed != z { DispatchQueue.main.async { self.session.zoomed = z } }
        dirty = true
    }

    private func zoom(to z: CGFloat, at p: CGPoint) {
        let g = guestPoint(p)
        zoom = min(max(z, 1), 10)
        origin = CGPoint(x: p.x - g.x * scale, y: p.y - g.y * scale)
        settle()
    }

    private func toggleZoom() {
        let at = CGPoint(x: origin.x + pointer.x * scale, y: origin.y + pointer.y * scale)
        let steps = max(fill, 1.8)
        zoom(to: zoom > 1.01 ? 1 : steps, at: area.contains(at) ? at : CGPoint(x: area.midX, y: area.midY))
    }

    /// Scrolls so that the pointer stays inside the view.
    private func follow() {
        let a = area.insetBy(dx: min(60, area.width * 0.15), dy: min(48, area.height * 0.15))
        let p = CGPoint(x: origin.x + pointer.x * scale, y: origin.y + pointer.y * scale)
        origin.x += max(a.minX - p.x, 0) + min(a.maxX - p.x, 0)
        origin.y += max(a.minY - p.y, 0) + min(a.maxY - p.y, 0)
        settle()
    }

    private func guestPoint(_ p: CGPoint) -> CGPoint { CGPoint(x: (p.x - origin.x) / scale, y: (p.y - origin.y) / scale) }

    // MARK: Pointer

    private func movePointer(to g: CGPoint, follow f: Bool) {
        guard session.canControl, guest.width > 1, guest.height > 1, let c = session.client else { return }
        pointer = CGPoint(x: min(max(g.x, 0), guest.width - 1), y: min(max(g.y, 0), guest.height - 1))
        vein_pointer(c, Int32(pointer.x * 32767 / (guest.width - 1)), Int32(pointer.y * 32767 / (guest.height - 1)))
        if f { follow() }
        dirty = true
    }

    private func button(_ b: UInt16, _ down: Bool) { session.button(b, down) }
    private func click(_ b: UInt16) { button(b, true); button(b, false) }
    private func wheel(_ d: CGPoint) {
        guard session.canControl, let c = session.client else { return }
        // Fingers push the content, as everywhere on iOS. 40 points are one notch.
        wheelRest.x -= d.x * 3
        wheelRest.y += d.y * 3
        let x = Int32(wheelRest.x), y = Int32(wheelRest.y)
        if x != 0 || y != 0 { vein_wheel(c, x, y) }
        wheelRest.x -= CGFloat(x)
        wheelRest.y -= CGFloat(y)
    }

    private var wheelRest = CGPoint.zero
    private var dragging = false
    private var tapEnded = -1.0, touchBegan = 0.0
    private let bump = UIImpactFeedbackGenerator(style: .medium)

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) {
        super.touchesBegan(touches, with: event)
        touchBegan = CACurrentMediaTime()
        fling = nil
    }

    // MARK: Gestures

    private func addGestures() {
        func add<G: UIGestureRecognizer>(_ g: G, _ set: (G) -> Void) {
            set(g)
            g.delegate = self
            g.cancelsTouchesInView = false
            addGestureRecognizer(g)
        }
        for n in 1...3 {
            add(UITapGestureRecognizer(target: self, action: #selector(tapped))) { $0.numberOfTouchesRequired = n }
            add(UIPanGestureRecognizer(target: self, action: n == 1 ? #selector(moved) : n == 2 ? #selector(twoFingers) : #selector(threeFingers))) {
                $0.minimumNumberOfTouches = n
                $0.maximumNumberOfTouches = n
                $0.name = "pan\(n)"
            }
        }
        add(UIPinchGestureRecognizer(target: self, action: #selector(pinched))) { $0.name = "pinch" }
        add(UILongPressGestureRecognizer(target: self, action: #selector(pressed))) { $0.minimumPressDuration = 0.4 }
    }

    func gestureRecognizer(_ a: UIGestureRecognizer, shouldRecognizeSimultaneouslyWith b: UIGestureRecognizer) -> Bool {
        Set([a.name, b.name]) == ["pan2", "pinch"]
    }

    @objc private func tapped(_ g: UITapGestureRecognizer) {
        guard !session.readOnly else { return }
        if session.pointerMode == .touch { movePointer(to: guestPoint(g.location(in: self)), follow: false) }
        click([Self.left, Self.right, Self.middle][g.numberOfTouchesRequired - 1])
        if g.numberOfTouchesRequired == 1 { tapEnded = CACurrentMediaTime() } else { bump.impactOccurred(intensity: 0.6) }
    }

    /// One finger: moves the pointer. Right after a tap, it drags. In touch mode it scrolls.
    @objc private func moved(_ g: UIPanGestureRecognizer) {
        let d = g.translation(in: self)
        g.setTranslation(.zero, in: self)
        if session.readOnly {
            origin.x += d.x
            origin.y += d.y
            settle()
            return
        }
        switch g.state {
        case .began:
            if touchBegan - tapEnded < 0.3 {
                if session.pointerMode == .touch { movePointer(to: guestPoint(g.location(in: self)), follow: false) }
                startDrag()
            }
            fallthrough
        case .changed:
            if session.pointerMode == .trackpad { nudge(d, g.velocity(in: self)) }
            else if dragging { movePointer(to: guestPoint(g.location(in: self)), follow: false) }
            else { scroll(d) }
        default:
            if dragging { endDrag() }
            else if session.pointerMode == .touch, g.state == .ended { fling = (g.velocity(in: self), zoom <= 1.01 || session.twoFingerWheel) }
        }
    }

    private func nudge(_ d: CGPoint, _ v: CGPoint) {
        // Slow is precise, fast crosses the screen.
        let gain = 1.1 + min(hypot(v.x, v.y) / 900, 1.6)
        movePointer(to: CGPoint(x: pointer.x + d.x * gain / scale, y: pointer.y + d.y * gain / scale), follow: true)
    }

    private func scroll(_ d: CGPoint) {
        if zoom > 1.01, !session.twoFingerWheel {
            origin.x += d.x
            origin.y += d.y
            settle()
        } else {
            wheel(d)
        }
    }

    private func startDrag() {
        dragging = true
        button(Self.left, true)
        bump.impactOccurred()
    }

    private func endDrag() {
        dragging = false
        button(Self.left, false)
    }

    /// Hold, then move to drag. Hold and let go for a right click.
    private var pressAt = CGPoint.zero
    @objc private func pressed(_ g: UILongPressGestureRecognizer) {
        guard !session.readOnly else { return }
        let p = g.location(in: self)
        switch g.state {
        case .began:
            pressAt = p
            if session.pointerMode == .touch { movePointer(to: guestPoint(p), follow: false) }
            bump.impactOccurred()
        case .changed:
            if !dragging {
                guard hypot(p.x - pressAt.x, p.y - pressAt.y) > 6 else { return }
                dragging = true
                button(Self.left, true)
            }
            if session.pointerMode == .touch { movePointer(to: guestPoint(p), follow: false) }
            else { movePointer(to: CGPoint(x: pointer.x + (p.x - pressAt.x) * 1.2 / scale, y: pointer.y + (p.y - pressAt.y) * 1.2 / scale), follow: true) }
            pressAt = p
        default:
            if dragging { endDrag() } else if g.state == .ended { click(Self.right) }
        }
    }

    // Two fingers pinch and pan the view, or turn the wheel. The first clear movement decides which.
    private enum Two { case undecided, view, wheel }
    private var two = Two.undecided
    private var pinchFrom: CGFloat = 1
    private var twoMoved = CGPoint.zero

    @objc private func pinched(_ g: UIPinchGestureRecognizer) {
        switch g.state {
        case .began: pinchFrom = 1
        case .changed:
            if two == .undecided, abs(g.scale - 1) > 0.07 { two = .view; pinchFrom = g.scale }
            if two == .view, g.numberOfTouches >= 2 {
                zoom(to: zoom * g.scale / pinchFrom, at: g.location(in: self))
                pinchFrom = g.scale
            }
        default: if panTwo?.state != .changed { two = .undecided }
        }
    }

    private weak var panTwo: UIPanGestureRecognizer?
    @objc private func twoFingers(_ g: UIPanGestureRecognizer) {
        panTwo = g
        let d = g.translation(in: self)
        g.setTranslation(.zero, in: self)
        switch g.state {
        case .began: twoMoved = d
        case .changed:
            if two == .undecided {
                twoMoved.x += d.x
                twoMoved.y += d.y
                guard hypot(twoMoved.x, twoMoved.y) > 12 else { return }
                two = session.readOnly || (zoom > 1.01 && !session.twoFingerWheel) ? .view : .wheel
            }
            if two == .view {
                origin.x += d.x
                origin.y += d.y
                settle()
            } else {
                wheel(d)
            }
        default:
            if g.state == .ended, two != .undecided { fling = (g.velocity(in: self), two == .wheel) }
            two = .undecided
        }
    }

    @objc private func threeFingers(_ g: UIPanGestureRecognizer) {
        wheel(g.translation(in: self))
        g.setTranslation(.zero, in: self)
        if g.state == .ended { fling = (g.velocity(in: self), true) }
    }

    // Keeps scrolling after the fingers leave.
    private var fling: (v: CGPoint, wheel: Bool)?
    private func glide(_ dt: CFTimeInterval) {
        guard var f = fling else { return }
        guard hypot(f.v.x, f.v.y) > 25, dt > 0 else { fling = nil; return }
        let d = CGPoint(x: f.v.x * dt, y: f.v.y * dt)
        if f.wheel { wheel(d) } else {
            origin.x += d.x
            origin.y += d.y
            settle()
        }
        let keep = pow(0.04, dt)
        f.v = CGPoint(x: f.v.x * keep, y: f.v.y * keep)
        fling = f
    }

    // MARK: Keyboard

    override var canBecomeFirstResponder: Bool { true }
    // Always first responder, so a hardware keyboard works with the on-screen one hidden.
    override var inputView: UIView? { session.keyboardShown ? nil : noKeyboard }
    override var inputAccessoryView: UIView? { session.keyboardShown ? bar : nil }
    private var keyboardWas = false

    func syncKeyboard() {
        if !isFirstResponder { becomeFirstResponder() }
        if keyboardWas != session.keyboardShown {
            keyboardWas = session.keyboardShown
            reloadInputViews()
        }
        bar.refresh()
    }

    @objc private func keyboardMoved(_ n: Notification) {
        guard let end = n.userInfo?[UIResponder.keyboardFrameEndUserInfoKey] as? CGRect, let window else { return }
        let f = convert(window.screen.coordinateSpace.convert(end, to: window), from: window)
        let h = session.keyboardShown ? max(0, bounds.maxY - f.minY) : 0
        guard h != keyboardHeight else { return }
        // The same magnification, so opening the keyboard does not shrink the text.
        let was = scale
        keyboardHeight = h
        if guest.width > 0 { zoom = max(1, was / fit) }
        settle()
        if zoom > 1.01 && !session.readOnly { follow() }
    }

    var hasText: Bool { true }
    func insertText(_ text: String) { session.type(text) }
    func deleteBackward() { session.tap(14) }

    // The guest must get exactly what was typed.
    var autocorrectionType: UITextAutocorrectionType = .no
    var autocapitalizationType: UITextAutocapitalizationType = .none
    var spellCheckingType: UITextSpellCheckingType = .no
    var smartQuotesType: UITextSmartQuotesType = .no
    var smartDashesType: UITextSmartDashesType = .no
    var smartInsertDeleteType: UITextSmartInsertDeleteType = .no
    var inlinePredictionType: UITextInlinePredictionType = .no
    var keyboardAppearance: UIKeyboardAppearance = .dark
    var keyboardType: UIKeyboardType = .default

    override func pressesBegan(_ presses: Set<UIPress>, with event: UIPressesEvent?) { if !hardware(presses, true) { super.pressesBegan(presses, with: event) } }
    override func pressesEnded(_ presses: Set<UIPress>, with event: UIPressesEvent?) { if !hardware(presses, false) { super.pressesEnded(presses, with: event) } }
    override func pressesCancelled(_ presses: Set<UIPress>, with event: UIPressesEvent?) { if !hardware(presses, false) { super.pressesCancelled(presses, with: event) } }

    private func hardware(_ presses: Set<UIPress>, _ down: Bool) -> Bool {
        var any = false
        for p in presses {
            guard let k = p.key, let code = HID.evdev(k.keyCode) else { continue }
            session.key(code, down)
            any = true
        }
        return any
    }
}

/// The keys a phone keyboard lacks.
final class KeyBar: UIInputView {
    private let session: RemoteSession
    private var mods: [Mod: UIButton] = [:]

    init(_ s: RemoteSession) {
        session = s
        super.init(frame: CGRect(x: 0, y: 0, width: 400, height: 48), inputViewStyle: .keyboard)
        autoresizingMask = .flexibleWidth
        let scroll = UIScrollView(), row = UIStackView()
        scroll.showsHorizontalScrollIndicator = false
        row.spacing = 6
        for v in [scroll, row] { v.translatesAutoresizingMaskIntoConstraints = false }
        addSubview(scroll)
        scroll.addSubview(row)
        NSLayoutConstraint.activate([
            scroll.leadingAnchor.constraint(equalTo: safeAreaLayoutGuide.leadingAnchor), scroll.trailingAnchor.constraint(equalTo: safeAreaLayoutGuide.trailingAnchor),
            scroll.topAnchor.constraint(equalTo: topAnchor), scroll.bottomAnchor.constraint(equalTo: bottomAnchor),
            row.leadingAnchor.constraint(equalTo: scroll.contentLayoutGuide.leadingAnchor, constant: 8), row.trailingAnchor.constraint(equalTo: scroll.contentLayoutGuide.trailingAnchor, constant: -8),
            row.centerYAnchor.constraint(equalTo: scroll.frameLayoutGuide.centerYAnchor), row.heightAnchor.constraint(equalToConstant: 38),
            row.topAnchor.constraint(equalTo: scroll.contentLayoutGuide.topAnchor), row.bottomAnchor.constraint(equalTo: scroll.contentLayoutGuide.bottomAnchor),
        ])
        for (m, t) in [(Mod.meta, "Super"), (.ctrl, "Ctrl"), (.alt, "Alt"), (.shift, "Shift")] {
            let b = make(t)
            b.addAction(UIAction { [weak s] _ in s?.tapModifier(m) }, for: .touchUpInside)
            b.accessibilityHint = "Applies to the next key. Tap twice to lock."
            mods[m] = b
            row.addArrangedSubview(b)
        }
        var keys: [(String, UInt16, String)] = [("Esc", 1, "Escape"), ("Tab", 15, "Tab"), ("←", 105, "Left"), ("↓", 108, "Down"), ("↑", 103, "Up"), ("→", 106, "Right"),
            ("Del", 111, "Forward delete"), ("Home", 102, "Home"), ("End", 107, "End"), ("PgUp", 104, "Page up"), ("PgDn", 109, "Page down"), ("Ins", 110, "Insert"), ("PrtSc", 99, "Print screen")]
        for n in 1...12 { keys.append(("F\(n)", UInt16(n <= 10 ? 58 + n : 76 + n), "F\(n)")) }
        for (t, code, name) in keys {
            let b = make(t)
            b.accessibilityLabel = name
            b.addAction(UIAction { [weak s] _ in s?.barKey(code, true) }, for: .touchDown)
            b.addAction(UIAction { [weak s] _ in s?.barKey(code, false) }, for: [.touchUpInside, .touchUpOutside, .touchCancel])
            row.addArrangedSubview(b)
        }
        refresh()
    }

    required init?(coder: NSCoder) { fatalError() }

    private func make(_ title: String) -> UIButton {
        var c = UIButton.Configuration.gray()
        c.title = title
        c.contentInsets = .init(top: 6, leading: 12, bottom: 6, trailing: 12)
        c.titleTextAttributesTransformer = .init { var a = $0; a.font = UIFont(name: "OpenMono-Bold", size: 14) ?? .systemFont(ofSize: 15, weight: .medium); return a }
        c.baseForegroundColor = .label
        let b = UIButton(configuration: c)
        b.widthAnchor.constraint(greaterThanOrEqualToConstant: 42).isActive = true
        return b
    }

    func refresh() {
        for (m, b) in mods {
            let s = session.sticky[m] ?? .off
            b.configuration?.baseBackgroundColor = s == .off ? nil : s == .once ? UIColor(Blood.red).withAlphaComponent(0.55) : UIColor(Blood.hot)
            b.configuration?.baseForegroundColor = s == .locked ? .black : .label
            b.accessibilityValue = s == .off ? "off" : s == .once ? "next key" : "locked"
        }
    }
}
