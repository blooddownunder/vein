// usage: icon.swift OUT.png | icon.swift --mac APPICONSET   (the Mac set: a rounded tile with a margin, in every size)
import AppKit
typealias V = SIMD3<Double>
let n = 1024, r = 262.0, tip = 28.0, rise = 462.0, cx = 512.0, cy = 640.0
func unit(_ v: V) -> V { v / (v * v).sum().squareRoot() }
func mix(_ a: V, _ b: V, _ t: Double) -> V { a + (b - a) * min(1, max(0, t)) }
func smooth(_ a: Double, _ b: Double, _ x: Double) -> Double { let t = min(1, max(0, (x - a) / (b - a))); return t * t * (3 - 2 * t) }
/// Distance to the drop, as in libs/apple/Blood.metal (after Inigo Quilez, MIT).
func drop(_ x: Double, _ y: Double) -> Double {
    let px = abs(x), py = -y, b = (r - tip) / rise, a = (1 - b * b).squareRoot(), k = -b * px + a * py
    if k < 0 { return hypot(px, py) - r }
    if k > a * rise { return hypot(px, py - rise) - tip }
    return px * a + py * b - r
}
/// The pulse line, up is more.
func beat(_ x: Double) -> Double {
    func bump(_ at: Double, _ w: Double) -> Double { exp(-pow((x - at) / w, 2)) }
    return 24 * bump(-150, 30) - 46 * bump(-58, 17) + 210 * bump(0, 24) - 104 * bump(56, 20) + 44 * bump(176, 42)
}
let curve = stride(from: -520.0, through: 520.0, by: 2).map { SIMD2($0, 30 - beat($0)) }
func toLine(_ x: Double, _ y: Double) -> Double {
    let p = SIMD2(x, y), k = Int((x + 520) / 2)
    return (max(1, k - 45)..<min(curve.count, max(2, k + 45))).map { i in
        let a = curve[i - 1], d = curve[i] - a, t = min(1, max(0, ((p - a) * d).sum() / (d * d).sum())), e = p - a - d * t
        return (e * e).sum()
    }.min()!.squareRoot()
}
var seed: UInt64 = 77
func random() -> Double { seed = seed &* 6364136223846793005 &+ 1442695040888963407; return Double(seed >> 33) / Double(1 << 31) }

let space = CGColorSpace(name: CGColorSpace.sRGB)!
let c = CGContext(data: nil, width: n, height: n, bitsPerComponent: 8, bytesPerRow: n * 4, space: space, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!
func color(_ r: Double, _ g: Double, _ b: Double, _ a: Double = 1) -> CGColor { CGColor(srgbRed: r, green: g, blue: b, alpha: a) }
c.setFillColor(color(0.045, 0.035, 0.04)); c.fill(CGRect(x: 0, y: 0, width: n, height: n))
let glow = CGGradient(colorsSpace: space, colors: [color(0.42, 0.02, 0.07), color(0.16, 0.012, 0.03), color(0.045, 0.035, 0.04)] as CFArray, locations: [0, 0.5, 1])!
c.drawRadialGradient(glow, startCenter: CGPoint(x: 512, y: 400), startRadius: 0, endCenter: CGPoint(x: 512, y: 440), endRadius: 660, options: [.drawsAfterEndLocation])
c.setLineCap(.round); c.setLineJoin(.round)
func grow(_ from: CGPoint, _ angle: Double, _ width: Double, _ depth: Int) {
    var at = from, a = angle
    c.setStrokeColor(color(0.60, 0.05, 0.12, 0.55)); c.setLineWidth(width); c.move(to: at)
    for _ in 0..<4 {
        a += (random() - 0.5) * 0.6
        let step = 26 + random() * 26, next = CGPoint(x: at.x + cos(a) * step, y: at.y + sin(a) * step), bend = a + (random() - 0.5) * 0.9
        c.addQuadCurve(to: next, control: CGPoint(x: at.x + cos(bend) * step / 2, y: at.y + sin(bend) * step / 2)); at = next
    }
    c.strokePath()
    if depth > 0 { grow(at, a - 0.4 - random() * 0.3, width * 0.66, depth - 1); grow(at, a + 0.4 + random() * 0.3, width * 0.6, depth - 1) }
}
for k in 0..<7 { let a = Double(k) / 7 * 2 * .pi + 0.35; grow(CGPoint(x: 512 + cos(a) * 190, y: 420 + sin(a) * 190), a, 17, 4) }

let px = c.data!.bindMemory(to: UInt8.self, capacity: n * n * 4), light = unit(V(-0.45, -0.7, 0.6)), other = unit(V(0.55, 0.75, 0.3))
for y in 0..<n { for x in 0..<n {
    let i = (y * n + x) * 4, u = Double(x) + 0.5 - cx, v = Double(y) + 0.5 - cy, d = drop(u, v)
    var p = V(Double(px[i]), Double(px[i + 1]), Double(px[i + 2])) / 255
    if d > 0 { p = mix(p, V(0.80, 0.05, 0.13), 0.42 * exp(-d / 46)) }          // the drop's own light
    let line = toLine(u, v)
    if d > 0 { p = mix(p, V(1.0, 0.27, 0.36), (1 - smooth(8, 11, line)) * 0.95 * smooth(0, 14, d)) }
    if d < 1 {
        let depth = 190.0, t = min(1, max(0, -d / depth)), e = 1 - t
        var g = V((drop(u + 1, v) - drop(u - 1, v)) / 2, (drop(u, v + 1) - drop(u, v - 1)) / 2, 0)
        g /= max(0.4, hypot(g.x, g.y))
        g.x *= smooth(0, 150, abs(u)) // no crease along the middle
        let m = unit(V(g.x * e, g.y * e, max(0, 1 - g.x * g.x * e * e - g.y * g.y * e * e).squareRoot() + 0.05)), l = (m * light).sum()
        var q = mix(V(0.33, 0.008, 0.04), V(0.96, 0.14, 0.23), smooth(0, 0.95, l))
        q += V(0.85, 0.16, 0.22) * pow(max(0, (m * other).sum()), 3) * 0.55     // light through the far side
        q += V(1, 0.35, 0.40) * exp(-pow((d + 5) / 5, 2)) * 0.35
        let hx = (u + 108) * 0.93 + (v + 60) * 0.37, hy = -(u + 108) * 0.37 + (v + 60) * 0.93
        q = mix(q, V(1, 0.90, 0.90), (1 - smooth(0.35, 1, hypot(hx / 34, hy / 128))) * 0.8)
        q = mix(q, V(0.07, 0.01, 0.02), 1 - smooth(11, 14, line))               // the line is cut out of the drop
        p = mix(p, q, 1 - smooth(-0.7, 0.7, d))
    }
    for k in 0..<3 { px[i + k] = UInt8(min(255, max(0, p[k] * 255))) }
} }
func save(_ i: CGImage, _ path: String) { try! NSBitmapImageRep(cgImage: i).representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: path)) }
let art = c.makeImage()!, args = CommandLine.arguments
if args[1] != "--mac" { save(art, args[1]); exit(0) }
var images = [[String: String]]()
for (points, scale) in [(16, 1), (16, 2), (32, 1), (32, 2), (128, 1), (128, 2), (256, 1), (256, 2), (512, 1), (512, 2)] {
    let px = points * scale, k = Double(px) / 1024, name = "icon-\(points)@\(scale).png"
    let m = CGContext(data: nil, width: px, height: px, bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)!
    let tile = CGRect(x: 100 * k, y: 100 * k, width: 824 * k, height: 824 * k)
    m.interpolationQuality = .high
    m.addPath(CGPath(roundedRect: tile, cornerWidth: 185 * k, cornerHeight: 185 * k, transform: nil)); m.clip()
    m.draw(art, in: tile)
    save(m.makeImage()!, args[2] + "/" + name)
    images.append(["idiom": "mac", "size": "\(points)x\(points)", "scale": "\(scale)x", "filename": name])
}
let list: [String: Any] = ["images": images, "info": ["version": 1, "author": "xcode"]]
try! JSONSerialization.data(withJSONObject: list, options: .prettyPrinted).write(to: URL(fileURLWithPath: args[2] + "/Contents.json"))
