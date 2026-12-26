// A Vein client without a window, on the same code as the app. Runs on macOS.
// usage: probe HOST:PORT KEYFILE SECONDS [DUMP]   (S freezes the test guest before the dump)
// SOUND=FILE saves the sound as raw 32-bit stereo at 48 kHz. CLIP=TEXT sends a clipboard. Clipboards from the guest go to CLIPS-*.
import CoreVideo
import Foundation

setvbuf(stdout, nil, _IOLBF, 0)
let a = CommandLine.arguments
let at = a[1].split(separator: ":"), hex = try! String(contentsOfFile: a[2], encoding: .utf8).trimmingCharacters(in: .whitespacesAndNewlines)
let key = stride(from: 0, to: 64, by: 2).map { UInt8(hex.dropFirst($0).prefix(2), radix: 16)! }
let c = vein_open(String(at[0]), UInt16(at[1])!, key, true, true)!
let env = ProcessInfo.processInfo.environment

var tiles = [UInt8](), owner = [UInt8](), w = 0, h = 0, cols = 0
var image: CVPixelBuffer?
var shown = 0, gaps = [Double](), lastShown = 0.0, waits = 0.0
func now() -> Double { ProcessInfo.processInfo.systemUptime }

func take() -> Bool {
    var f = VeinFrame()
    guard vein_frame_begin(c, &f) else { return false }
    let W = Int(f.width), H = Int(f.height)
    if W != w || H != h { w = W; h = H; cols = Int(f.cols); tiles = [UInt8](repeating: 0, count: w * h * 4) }
    for y in Int(f.y0)..<max(Int(f.y0), Int(f.y1)) {
        let o = (y * w + Int(f.x0)) * 4, n = Int(f.x1 - f.x0) * 4
        tiles.withUnsafeMutableBytes { $0.baseAddress!.advanced(by: o).copyMemory(from: f.pixels + o, byteCount: n) }
    }
    owner = Array(UnsafeBufferPointer(start: f.video_tiles, count: Int(f.cols * f.rows)))
    image = f.video.map { Unmanaged<CVPixelBuffer>.fromOpaque($0).takeUnretainedValue() }
    vein_frame_end(c)
    return true
}

/// The picture as the app draws it.
func composite() -> [UInt8] {
    var out = tiles
    guard let image, owner.contains(1) else { return out }
    CVPixelBufferLockBaseAddress(image, .readOnly)
    let Y = CVPixelBufferGetBaseAddressOfPlane(image, 0)!.assumingMemoryBound(to: UInt8.self), ys = CVPixelBufferGetBytesPerRowOfPlane(image, 0)
    let C = CVPixelBufferGetBaseAddressOfPlane(image, 1)!.assumingMemoryBound(to: UInt8.self), cs = CVPixelBufferGetBytesPerRowOfPlane(image, 1)
    func b(_ v: Double) -> UInt8 { UInt8(max(0, min(255, v.rounded()))) }
    for y in 0..<h { for x in 0..<w where owner[y / 16 * cols + x / 16] == 1 {
        let l = Double(Y[y * ys + x]), u = Double(C[y / 2 * cs + x / 2 * 2]) - 128, v = Double(C[y / 2 * cs + x / 2 * 2 + 1]) - 128, o = (y * w + x) * 4
        out[o] = b(l + 1.8556 * u); out[o + 1] = b(l - 0.1873 * u - 0.4681 * v); out[o + 2] = b(l + 1.5748 * v)
    } }
    CVPixelBufferUnlockBaseAddress(image, .readOnly)
    return out
}

func dump(_ name: String) {
    let px = composite()
    var d = Data()
    for v in [UInt32(w), UInt32(h)] { withUnsafeBytes(of: v) { d.append(contentsOf: $0) } }
    d.append(contentsOf: px)
    try! d.write(to: URL(fileURLWithPath: name))
}

func pump(_ seconds: Double, report: Bool) {
    let end = now() + seconds
    var mark = now(), s0 = vein_stats(c), n0 = shown
    while now() < end {
        if take() {
            let t = now()
            if lastShown > 0 { gaps.append((t - lastShown) * 1000) }
            lastShown = t
            shown += 1
        } else { usleep(300) }
        takeClip()
        if report, now() - mark >= 1 {
            let s = vein_stats(c), t = now() - mark
            func m(_ a: UInt64, _ b: UInt64) -> Double { Double(a - b) * 8e-6 / t }
            print(String(format: "shown %.0f/s  guest %.0f/s  %.1f Mb/s (tiles %.1f, video %.1f, may use %d)  pictures %.0f/s  video on %d%%  inexact %d  encode %.1f ms  decode %.1f ms  rtt %.1f ms  lost %d  sound %d ms, %d stalls", Double(shown - n0) / t,
                         Double(s.guest_frames - s0.guest_frames) / t, m(s.bytes, s0.bytes), m(s.tile_bytes, s0.tile_bytes), m(s.video_bytes, s0.video_bytes), s.video_rate / 1_000_000, Double(s.pictures - s0.pictures) / t,
                         s.total_tiles == 0 ? 0 : s.video_now * 100 / s.total_tiles, s.lossy_now, Double(s.encode_us) / 1000, Double(s.decode_us) / 1000, Double(s.rtt_us) / 1000, s.lost - s0.lost, s.sound_ms, s.stalls))
            mark = now(); s0 = s; n0 = shown
        }
    }
}

/// Takes sound at the pace of sound hardware.
if let name = env["SOUND"] {
    FileManager.default.createFile(atPath: name, contents: nil)
    let f = FileHandle(forWritingAtPath: name)!
    Thread {
        var l = [Float](repeating: 0, count: 480), r = l, due = now()
        while true {
            vein_sound(c, &l, &r, 480)
            var d = [Float]()
            for i in 0..<480 { d.append(l[i]); d.append(r[i]) }
            d.withUnsafeBytes { f.write(Data($0)) }
            due += 0.01
            usleep(UInt32(max(0, due - now()) * 1e6))
        }
    }.start()
}
var clips = 0
func takeClip() {
    var kind: UInt32 = 0, data: UnsafeMutablePointer<UInt8>?, n = 0
    guard vein_clip_take(c, &kind, &data, &n), let data else { return }
    let d = Data(bytesNoCopy: data, count: n, deallocator: .free)
    clips += 1
    print("clipboard from the guest: kind \(kind), \(n) bytes" + (kind == 1 && n < 200 ? ": " + String(decoding: d, as: UTF8.self) : ""))
    if let p = env["CLIPS"] { try? d.write(to: URL(fileURLWithPath: "\(p)-\(clips)")) }
}

let started = now()
while vein_state(c) == VEIN_CONNECTING, now() - started < 10 { usleep(10000) }
guard vein_state(c) == VEIN_CONNECTED else { print("not connected"); exit(1) }
if let t = env["CLIP"] { let d = t.hasPrefix("@") ? try! Data(contentsOf: URL(fileURLWithPath: String(t.dropFirst()))) : Data(t.utf8); d.withUnsafeBytes { vein_clip_send(c, t.hasSuffix(".png") ? 2 : 1, $0.bindMemory(to: UInt8.self).baseAddress, d.count) } }
pump(Double(a[3])!, report: true)
gaps.sort()
if gaps.count > 10 { print(String(format: "between frames: median %.1f ms, 95%% %.1f ms, 99%% %.1f ms, longest %.1f ms", gaps[gaps.count / 2], gaps[gaps.count * 95 / 100], gaps[gaps.count * 99 / 100], gaps.last!)) }
if a.count > 4 {
    dump(a[4] + ".moving")
    vein_key(c, 31, true); vein_key(c, 31, false)
    pump(2.5, report: false)
    print("video tiles after the freeze: \(owner.reduce(0) { $0 + Int($1) })")
    dump(a[4])
}
vein_close(c)
usleep(200000)
