import SwiftUI

/// What the two live panels show, worked out twice a second from the client's running totals.
final class HudModel: ObservableObject {
    struct Point { var exact = 0.0, video = 0.0, sound = 0.0, total = 0.0 } // Mb/s

    private(set) var history: [Point] = []
    @Published private(set) var now = Point()
    private(set) var shownRate = 0.0, guestRate = 0.0, lossPercent = 0.0, ratio = 0.0
    private(set) var stats = VeinStats()
    static let points = 60

    private var past: [(at: Double, shown: Int, stats: VeinStats)] = []

    func reset() {
        past = []
        history = []
        now = Point()
        stats = VeinStats()
        (shownRate, guestRate, lossPercent, ratio) = (0, 0, 0, 0)
    }

    /// `shown` counts the pictures drawn on this iPhone.
    func sample(_ s: VeinStats, shown: Int, at t: Double) {
        if let l = past.last, t - l.at < 0.5 { return }
        past.append((t, shown, s))
        if past.count > 3 { past.removeFirst() }
        let old = past[0]
        guard t > old.at, s.bytes >= old.stats.bytes else { return }
        stats = s
        shownRate = Double(shown - old.shown) / (t - old.at)
        var p = Point(total: Double(s.bytes - old.stats.bytes) * 8e-6 / (t - old.at))
        // The server's totals carry the server's own time.
        let a = old.stats, u = Double(s.now_us &- a.now_us) * 1e-6
        if s.server, a.server, s.now_us > a.now_us, s.packets >= a.packets {
            p.exact = Double(s.tile_bytes &- a.tile_bytes) * 8e-6 / u
            p.video = Double(s.video_bytes &- a.video_bytes) * 8e-6 / u
            // Sound is what is left, while it plays.
            if s.sound_ms > 0 { p.sound = max(0, p.total - p.exact - p.video) }
            guestRate = Double(s.guest_frames &- a.guest_frames) / u
            lossPercent = Double(s.lost &- a.lost) * 100 / Double(max(1, s.packets &- a.packets))
            let coded = Double((s.tile_bytes &- a.tile_bytes) + (s.video_bytes &- a.video_bytes))
            // 16 x 16 pixels of 3 bytes in every tile.
            ratio = coded > 20_000 ? Double((s.tiles &- a.tiles) + (s.video_tiles &- a.video_tiles)) * 768 / coded : 0
        }
        history.append(p)
        if history.count > Self.points { history.removeFirst() }
        now = p // redraws the panels, so it comes last
    }
}

private enum Ink {
    // Red cells, plasma and violet: checked for colour blindness on this panel. Video is also hatched.
    static let exact = Blood.red, video = Color(red: 0xc9 / 255, green: 0x85 / 255, blue: 0), quick = Color(red: 0x8a / 255, green: 0x6f / 255, blue: 0xe0 / 255)
    static let text = Blood.bone, dim = Color(red: 0.74, green: 0.69, blue: 0.70), panel = Color(red: 0.05, green: 0.04, blue: 0.04).opacity(0.9)

    static func hatch(_ g: GraphicsContext, _ area: Path, _ size: CGSize) {
        g.drawLayer { l in
            l.clip(to: area)
            var p = Path()
            for x in stride(from: -size.height, through: size.width, by: 4) { p.move(to: CGPoint(x: x, y: size.height)); p.addLine(to: CGPoint(x: x + size.height, y: 0)) }
            l.stroke(p, with: .color(Color(red: 0.05, green: 0.04, blue: 0.04).opacity(0.6)), lineWidth: 1.2)
        }
    }
}

private func rate(_ v: Double) -> String { v < 9.95 ? String(format: "%.1f", v) : String(format: "%.0f", v) }
private func ms(_ us: UInt32) -> String { us == 0 ? "–" : String(format: "%.1f ms", Double(us) / 1000) }

struct Huds: View {
    @ObservedObject var model: HudModel
    let bandwidth: Bool, picture: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            if bandwidth { BandwidthHud(m: model) }
            if picture { PictureHud(m: model) }
        }
        .environment(\.colorScheme, .dark)
        .dynamicTypeSize(...DynamicTypeSize.large)
        .allowsHitTesting(false)
    }
}

private struct Panel<Content: View>: View {
    @ViewBuilder let content: Content
    var body: some View {
        VStack(alignment: .leading, spacing: 5) { content }
            .font(.blood(11, .caption2)).foregroundStyle(Ink.text)
            .padding(10).frame(width: 212, alignment: .leading)
            .background(Ink.panel)
            .overlay(alignment: .top) { Rectangle().fill(Blood.red).frame(height: 2.5).inked(3, seed: 17) }
    }
}

private struct Headline: View {
    let value: String, unit: String, note: String, level: Double
    var body: some View {
        HStack(alignment: .firstTextBaseline, spacing: 4) {
            DropGauge(level: level).frame(height: 20).alignmentGuide(.firstTextBaseline) { $0[.bottom] }.padding(.trailing, 3)
            Text(value).font(.brand(24, .title3))
            Text(unit).foregroundStyle(Ink.dim)
            Spacer(minLength: 4)
            Text(note).foregroundStyle(Ink.dim)
        }
        .lineLimit(1)
    }
}

private struct Line: View {
    var mark: Color?
    let name: String, value: String
    var body: some View {
        HStack(spacing: 5) {
            if let mark { Swatch(color: mark, hatched: mark == Ink.video).frame(width: 9, height: 9) }
            Text(name).foregroundStyle(Ink.dim)
            Spacer(minLength: 4)
            Text(value)
        }
        .lineLimit(1)
    }
}

private struct Swatch: View {
    let color: Color, hatched: Bool
    var body: some View {
        Canvas { g, size in
            let all = Path(CGRect(origin: .zero, size: size))
            g.fill(all, with: .color(color))
            if hatched { Ink.hatch(g, all, size) }
        }
    }
}

struct BandwidthHud: View {
    @ObservedObject var m: HudModel

    var body: some View {
        let peak = m.history.map { max($0.total, $0.exact + $0.video + $0.sound) }.max() ?? 0
        Panel {
            Headline(value: rate(m.now.total), unit: "Mb/s", note: "peak \(rate(peak))", level: m.now.total / max(peak, 1))
            graph(max(peak, 1)).frame(height: 34).accessibilityHidden(true)
            if m.stats.server {
                Line(mark: Ink.exact, name: "Exact tiles", value: "\(rate(m.now.exact)) Mb/s")
                Line(mark: Ink.video, name: "Video", value: "\(rate(m.now.video)) Mb/s")
                if m.stats.sound_ms > 0 { Line(mark: Ink.quick, name: "Sound", value: "\(rate(m.now.sound)) Mb/s") }
                if m.stats.video_now > 0 { Line(name: "Video limit", value: "\(m.stats.video_rate / 1_000_000) Mb/s") }
                Line(name: "Round trip", value: ms(m.stats.rtt_us))
                Line(name: "Resent", value: String(format: "%.1f%%", m.lossPercent))
                if m.stats.sound_ms > 0 { Line(name: "Sound delay", value: "\(m.stats.sound_ms) ms") }
            } else {
                Line(name: "Input round trip", value: ms(m.stats.input_us))
            }
        }
        .accessibilityElement(children: .combine).accessibilityIdentifier("hud.bandwidth")
    }

    /// The last 30 seconds: sound on video on exact tiles.
    private func graph(_ top: Double) -> some View {
        Canvas { g, size in
            let n = m.history.count, step = size.width / Double(HudModel.points - 1)
            func area(_ low: (HudModel.Point) -> Double, _ high: (HudModel.Point) -> Double) -> Path {
                var p = Path()
                guard n > 1 else { return p }
                func at(_ i: Int, _ v: Double) -> CGPoint {
                    CGPoint(x: size.width - Double(n - 1 - i) * step, y: size.height * (1 - min(1, v / top)))
                }
                p.move(to: at(0, high(m.history[0])))
                for i in 1..<n { p.addLine(to: at(i, high(m.history[i]))) }
                for i in stride(from: n - 1, through: 0, by: -1) { p.addLine(to: at(i, low(m.history[i]))) }
                p.closeSubpath()
                return p
            }
            if m.stats.server {
                g.fill(area({ _ in 0 }, { $0.exact }), with: .color(Ink.exact))
                let video = area({ $0.exact }, { $0.exact + $0.video })
                g.fill(video, with: .color(Ink.video))
                Ink.hatch(g, video, size)
                g.fill(area({ $0.exact + $0.video }, { $0.exact + $0.video + $0.sound }), with: .color(Ink.quick))
            } else {
                g.fill(area({ _ in 0 }, { $0.total }), with: .color(Ink.exact))
            }
            g.fill(Path(CGRect(x: 0, y: size.height - 0.5, width: size.width, height: 0.5)), with: .color(Color(white: 0.4)))
        }
    }
}

struct PictureHud: View {
    @ObservedObject var m: HudModel

    var body: some View {
        let s = m.stats, all = Double(max(1, s.total_tiles))
        let video = Double(s.video_now) / all, quick = min(Double(s.lossy_now) / all, 1 - video), exact = 1 - video - quick
        Panel {
            Headline(value: String(format: "%.0f", m.shownRate), unit: "fps", note: s.server ? String(format: "VM draws %.0f", m.guestRate) : "", level: m.shownRate / 60)
            if s.server {
                GeometryReader { g in
                    HStack(spacing: 2) {
                        ForEach([(0, exact, Ink.exact), (1, video, Ink.video), (2, quick, Ink.quick)].filter { $0.1 > 0.004 }, id: \.0) { _, part, color in
                            Swatch(color: color, hatched: color == Ink.video).frame(width: max(3, (g.size.width - 4) * part))
                        }
                    }
                }
                .frame(height: 11).inked(1.4, seed: 2).accessibilityHidden(true)
                Line(mark: Ink.exact, name: "Exact", value: share(exact))
                Line(mark: Ink.video, name: "HEVC video", value: share(video))
                Line(mark: Ink.quick, name: "Quick, then exact", value: share(quick))
                Line(name: "Compression", value: m.ratio > 0 ? String(format: m.ratio < 9.95 ? "%.1f : 1" : "%.0f : 1", m.ratio) : "idle")
                if s.video_now > 0 {
                    Line(name: "Encode", value: ms(s.encode_us))
                    Line(name: "Decode", value: ms(s.decode_us))
                }
            } else {
                Line(name: "Compression", value: "Exact tiles")
            }
        }
        .accessibilityElement(children: .combine).accessibilityIdentifier("hud.picture")
    }

    private func share(_ v: Double) -> String { v > 0 && v < 0.01 ? "< 1%" : String(format: "%.0f%%", v * 100) }
}
