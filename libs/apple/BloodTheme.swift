import CoreText
import SwiftUI

/// The look of both apps, after blood-lang.org and the apps around it: ink black, one red, Anton, OpenMono and torn labels.
enum Blood {
    static let ground = Color(red: 0.039, green: 0.039, blue: 0.039), raised = Color(red: 0.086, green: 0.071, blue: 0.075)
    static let rule = Color(red: 0.23, green: 0.10, blue: 0.13)
    static let red = Color(red: 0.863, green: 0.122, blue: 0.227) // #dc1f3a
    static let hot = Color(red: 1, green: 0.259, blue: 0.345)     // #ff4258: small text, and under black text
    static let bone = Color(red: 0.96, green: 0.94, blue: 0.92), dim = Color(red: 0.66, green: 0.61, blue: 0.62)

    static func loadFonts() {
        let urls = Bundle.main.urls(forResourcesWithExtension: "ttf", subdirectory: nil) ?? []
        CTFontManagerRegisterFontURLs(urls as CFArray, .process, true, nil)
    }

    /// Still pictures of the moving parts show this moment: a drop about to let go.
    static let stillTime = 2.3
    static func seconds(_ d: Date) -> Double { d.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: 3200) }
}

extension Font {
    static func brand(_ size: CGFloat, _ style: TextStyle = .largeTitle) -> Font { .custom("Anton-Regular", size: size, relativeTo: style) }
    static func blood(_ size: CGFloat, _ style: TextStyle = .body) -> Font { .custom("OpenMonoKinky-Regular", size: size, relativeTo: style) }
    static func bloodBold(_ size: CGFloat, _ style: TextStyle = .body) -> Font { .custom("OpenMono-Bold", size: size, relativeTo: style) }
}

extension View {
    /// Ragged edges, as if printed with too much ink.
    func inked(_ amount: Double = 3, seed: Double = 3) -> some View {
        distortionEffect(ShaderLibrary.ink(.float(amount), .float(seed)), maxSampleOffset: CGSize(width: amount, height: amount))
    }

    /// A sheet or form in the same black.
    func bloodForm() -> some View { font(.blood(16)).scrollContentBackground(.hidden).background(Blood.ground).tint(Blood.hot) }
}

struct DropShape: Shape {
    func path(in r: CGRect) -> Path {
        let w = min(r.width, r.height * 0.7), h = w / 0.7, big = w / 2, tip = CGPoint(x: r.midX, y: r.midY - h / 2)
        let c = CGPoint(x: r.midX, y: tip.y + h - big), angle = asin(big / (h - big))
        var p = Path()
        p.addArc(center: c, radius: big, startAngle: .radians(-angle), endAngle: .radians(.pi + angle), clockwise: false)
        p.addArc(tangent1End: tip, tangent2End: CGPoint(x: c.x + big * cos(angle), y: c.y - big * sin(angle)), radius: big * 0.13)
        p.closeSubpath()
        return p
    }
}

/// A small drop that holds as much as `level` says.
struct DropGauge: View {
    let level: Double
    var empty = Color(white: 0.24)
    var body: some View {
        DropShape().fill(empty).overlay {
            GeometryReader { g in Rectangle().fill(Blood.red).frame(height: g.size.height * min(1, max(0, level))).frame(maxHeight: .infinity, alignment: .bottom) }.clipShape(DropShape())
        }
        .aspectRatio(0.7, contentMode: .fit).accessibilityHidden(true)
    }
}

/// Black words on a torn red label. Quiet ones are only an outline.
struct Stamp: View {
    let text: String
    var quiet = false, seed = 5.0
    var body: some View {
        Text(text).textCase(.uppercase).font(.bloodBold(12.5, .footnote)).tracking(0.6).lineLimit(1)
            .foregroundStyle(quiet ? Blood.dim : Blood.ground).padding(.horizontal, 8).padding(.vertical, 4)
            .background { if quiet { Rectangle().strokeBorder(Color(white: 0.36)).inked(2, seed: seed) } else { Rectangle().fill(Blood.hot).inked(2.8, seed: seed) } }
    }
}

struct StampButton: ButtonStyle {
    func makeBody(configuration c: Configuration) -> some View {
        c.label.textCase(.uppercase).font(.bloodBold(15)).tracking(0.6).lineLimit(1).foregroundStyle(Blood.ground)
            .padding(.horizontal, 18).padding(.vertical, 11)
            .background { Rectangle().fill(c.isPressed ? Blood.red : Blood.hot).inked(3.2, seed: 9) }
            .contentShape(.rect).scaleEffect(c.isPressed ? 0.97 : 1)
    }
}

struct PlainInkButton: ButtonStyle {
    func makeBody(configuration c: Configuration) -> some View {
        c.label.textCase(.uppercase).font(.blood(15)).tracking(0.6).lineLimit(1).foregroundStyle(c.isPressed ? Blood.hot : Blood.bone)
            .padding(.vertical, 6).overlay(alignment: .bottom) { Rectangle().fill(Blood.red).frame(height: 2.5).inked(3, seed: 21) }
            .padding(.horizontal, 12).padding(.vertical, 5).contentShape(.rect)
    }
}

/// Draws at the display's pace; stands still when paused or when Reduce Motion is on.
struct Flowing<Content: View>: View {
    var paused = false, pace = 60.0
    @ViewBuilder let content: (Double) -> Content
    @Environment(\.accessibilityReduceMotion) private var still
    #if os(macOS)
    @Environment(\.controlActiveState) private var active
    @State private var frozenTime: Double?

    private var resting: Bool {
        #if DEBUG
        // Measure a focused window without taking focus from the person running the test.
        if ProcessInfo.processInfo.environment["VEIN_TEST_ACTIVE"] == "1" { return paused }
        #endif
        return paused || active == .inactive
    }
    #endif

    var body: some View {
        Group {
            if still { content(Blood.stillTime) } else {
                #if os(macOS)
                // A focused window can sit overnight. Show one drop cycle, then
                // stop scheduling display updates until the window is active again.
                TimelineView(.animation(minimumInterval: 1 / pace, paused: resting || frozenTime != nil)) { t in
                    content(frozenTime ?? Blood.seconds(t.date))
                }
                .task(id: resting) {
                    guard !resting else { return }
                    frozenTime = nil
                    do { try await Task.sleep(for: .seconds(3.2)) } catch { return }
                    frozenTime = Blood.seconds(.now)
                }
                #else
                TimelineView(.animation(minimumInterval: 1 / pace, paused: paused)) { t in content(Blood.seconds(t.date)) }
                #endif
            }
        }
        .allowsHitTesting(false).accessibilityHidden(true)
    }
}

/// Blood from the top edge, and the line that its drops land on.
struct Bleed: View {
    var paused = false
    /// Where the drop falls, as a share of the width.
    var at = 0.74
    var body: some View {
        GeometryReader { g in
            Flowing(paused: paused) { t in
                Rectangle().colorEffect(ShaderLibrary.bleed(.float2(g.size), .float(t), .float(g.size.width * at)))
            }
        }
    }
}

struct HeartMonitor: View {
    var beating = true
    var body: some View {
        GeometryReader { g in
            Flowing { t in Rectangle().colorEffect(ShaderLibrary.monitor(.float2(g.size), .float(t), .float(beating ? 1 : 0))) }
        }
    }
}

struct Vial: View, Animatable {
    var level: Double, beating = true
    var animatableData: Double { get { level } set { level = newValue } }
    var body: some View {
        GeometryReader { g in
            Flowing(paused: !beating) { t in Rectangle().colorEffect(ShaderLibrary.vial(.float2(g.size), .float(t), .float(level), .float(beating ? 1 : 0))) }
        }
    }
}

/// Veins that grow in from a corner, very dark, behind the lists.
struct Veins: View {
    var body: some View {
        Canvas { g, size in
            var seed: UInt64 = 0x5eed_b100d
            func random() -> Double {
                seed = seed &* 6364136223846793005 &+ 1442695040888963407
                return Double(seed >> 33) / Double(1 << 31)
            }
            func grow(_ from: CGPoint, _ angle: Double, _ width: Double, _ depth: Int) {
                var p = Path(), at = from, a = angle
                p.move(to: at)
                for _ in 0..<(3 + Int(random() * 4)) {
                    a += (random() - 0.5) * 0.7
                    let step = 12 + random() * 20, next = CGPoint(x: at.x + cos(a) * step, y: at.y + sin(a) * step), bend = a + (random() - 0.5)
                    p.addQuadCurve(to: next, control: CGPoint(x: at.x + cos(bend) * step * 0.5, y: at.y + sin(bend) * step * 0.5))
                    at = next
                }
                g.stroke(p, with: .color(Blood.red.opacity(0.10 + 0.05 * Double(depth) / 8)), style: StrokeStyle(lineWidth: width, lineCap: .round, lineJoin: .round))
                guard depth > 0 else { return }
                grow(at, a - 0.25 - random() * 0.45, width * 0.74, depth - 1)
                if random() < 0.86 { grow(at, a + 0.25 + random() * 0.5, width * 0.62, depth - 1) }
            }
            grow(CGPoint(x: size.width + 6, y: size.height + 6), -2.2, 9, 8)
            grow(CGPoint(x: size.width + 6, y: size.height * 0.55), 2.9, 5, 6)
        }
        .drawingGroup().allowsHitTesting(false).accessibilityHidden(true)
    }
}

/// What lies behind the lists: slow dark red, and veins that swell a little with every drop that lands.
struct Tide: View {
    var paused = false, veins = true
    var body: some View {
        GeometryReader { g in
            Flowing(paused: paused, pace: 30) { t in
                ZStack {
                    Rectangle().colorEffect(ShaderLibrary.tide(.float2(g.size), .float(t)))
                    if veins { Veins().opacity(0.72 + 0.28 * exp(-t.truncatingRemainder(dividingBy: 3.2) * 1.6)) }
                }
            }
        }
        .background(Blood.ground).ignoresSafeArea()
    }
}

/// The top of the connection list: blood, the name, and the line with a heartbeat.
struct Masthead: View {
    var paused = false, size: CGFloat = 84
    var compact = false
    var body: some View {
        ZStack(alignment: .bottomLeading) {
            Bleed(paused: paused)
            VStack(alignment: .leading, spacing: size * 0.13) {
                HStack(alignment: .center, spacing: size * 0.12) {
                    DropShape().fill(Blood.red).frame(width: size * 0.62, height: size * 0.89)
                    Text("VEIN").font(.custom("Anton-Regular", fixedSize: size)).foregroundStyle(Blood.red).frame(height: size * 0.95)
                }
                .padding(4).inked(size * 0.022).padding(-4)
                .accessibilityElement(children: .ignore).accessibilityLabel("Vein").accessibilityAddTraits(.isHeader)
                if !compact {
                    HStack(spacing: 7) {
                        Text("remote screens,").font(.blood(15, .subheadline)).foregroundStyle(Blood.bone)
                        Stamp(text: "freshly drawn")
                    }
                    .dynamicTypeSize(...DynamicTypeSize.xLarge).accessibilityElement(children: .combine)
                }
            }
            .padding(.leading, 20).padding(.bottom, compact ? 16 : 46)
        }
    }
}

struct NoConnections: View {
    var compact = false
    var body: some View {
        VStack(spacing: 12) {
            if !compact { DropGauge(level: 0).frame(height: 54) }
            Text("PAIR A COMPUTER").font(.brand(28, .title)).foregroundStyle(Blood.bone)
            #if os(iOS)
            Text("Show a code on the computer, then scan it here or with Camera.")
                .font(.blood(15)).foregroundStyle(Blood.dim).multilineTextAlignment(.center)
            #else
            Text("Copy a fresh invitation on the computer, then paste it here.")
                .font(.blood(15)).foregroundStyle(Blood.dim).multilineTextAlignment(.center)
            #endif
        }
        .padding()
    }
}

struct WrittenInBlood: View {
    var body: some View {
        HStack(spacing: 6) { Text("codec written in").font(.blood(12, .caption)).foregroundStyle(Blood.dim); Stamp(text: "Blood", seed: 31).scaleEffect(0.85, anchor: .leading) }
            .accessibilityElement(children: .combine)
    }
}

struct Burst: View, Animatable {
    var at: Double
    var animatableData: Double { get { at } set { at = newValue } }
    var body: some View {
        GeometryReader { g in Rectangle().colorEffect(ShaderLibrary.burst(.float2(g.size), .float(at))) }.ignoresSafeArea()
    }
}

/// A short message over the remote screen.
struct Note<Content: View>: View {
    @ViewBuilder let content: Content
    var body: some View {
        HStack(spacing: 12) { content }
            .font(.blood(14, .subheadline)).foregroundStyle(Blood.bone).padding(.horizontal, 14).padding(.vertical, 8)
            .background { Rectangle().fill(Blood.ground.opacity(0.94)) }
            .overlay(alignment: .bottom) { Rectangle().fill(Blood.red).frame(height: 2.5).inked(3, seed: 13) }
    }
}
