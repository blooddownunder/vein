import SwiftUI

#if DEBUG
/// VEIN_LOOK=FILE: a test build photographs its own window once, and quits.
enum Look {
    @_silgen_name("CGWindowListCreateImage") private static func grab(_ r: CGRect, _ list: UInt32, _ id: UInt32, _ how: UInt32) -> Unmanaged<CGImage>?
    static func take() {
        guard let file = ProcessInfo.processInfo.environment["VEIN_LOOK"] else { return }
        Task { @MainActor in
            try? await Task.sleep(for: .seconds(4))
            for w in NSApp.windows where w.isVisible && w.frame.width > 200 {
                if let i = grab(.null, 8, UInt32(w.windowNumber), 1)?.takeRetainedValue() { try? NSBitmapImageRep(cgImage: i).representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: file)) }
            }
            NSApp.terminate(nil)
        }
    }
}
#endif
