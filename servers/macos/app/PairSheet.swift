import CoreImage.CIFilterBuiltins
import SwiftUI

/// A code that the iPhone's camera reads. It holds this Mac's address and key.
struct PairSheet: View {
    @EnvironmentObject private var share: Share
    @Environment(\.dismiss) private var dismiss
    let addresses: [String]
    @State private var address = ""

    var body: some View {
        VStack(spacing: 16) {
            Text("Scan with your iPhone").font(.blood(20, .title3)).foregroundStyle(Blood.bone)
            if let code = Self.code(address.isEmpty ? addresses.first : address, share.key) {
                Image(decorative: code, scale: 1).interpolation(.none).resizable().frame(width: 260, height: 260)
                    .padding(8).background(.white)
                    .accessibilityElement().accessibilityLabel("Code with the address and key of this Mac")
            } else {
                Text("This Mac is not on a network.").font(.blood(16)).foregroundStyle(Blood.dim).frame(height: 276)
            }
            if addresses.count > 1 {
                Picker("Address", selection: $address) { ForEach(addresses, id: \.self) { Text($0).tag($0) } }.fixedSize()
            }
            Text("Open the Camera, point it here and tap the Vein link. The iPhone must be on the same network. The code holds the key, so show it to nobody else.")
                .font(.blood(12, .caption)).foregroundStyle(Blood.dim).multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true)
            Button("Done") { dismiss() }.buttonStyle(StampButton()).keyboardShortcut(.defaultAction)
        }
        .padding(24).frame(width: 360)
        .background(Blood.ground).tint(Blood.hot).preferredColorScheme(.dark)
        .onAppear { address = addresses.first ?? "" }
        // A client is in: the code has done its work, and must not stay on a shared screen.
        .onChange(of: share.status.connected) { _, on in if on { dismiss() } }
    }

    /// vein://HOST:PORT?name=NAME&key=KEY
    private static func code(_ host: String?, _ key: [UInt8]) -> CGImage? {
        guard let host else { return nil }
        var c = URLComponents()
        c.scheme = "vein"
        c.host = host
        c.port = Int(Share.port)
        c.queryItems = [URLQueryItem(name: "name", value: Host.current().localizedName ?? "Mac"), URLQueryItem(name: "key", value: ServerKey.hex(key))]
        guard let link = c.url?.absoluteString else { return nil }
        let f = CIFilter.qrCodeGenerator()
        f.message = Data(link.utf8)
        f.correctionLevel = "M"
        guard let i = f.outputImage else { return nil }
        return CIContext().createCGImage(i, from: i.extent)
    }
}
