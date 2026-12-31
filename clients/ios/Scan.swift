import SwiftUI
import Vision
import VisionKit

/// The system Camera also opens vein:// links when Vein is not running.
struct Scan: UIViewControllerRepresentable {
    let accept: (URL) -> Void
    let unavailable: () -> Void

    final class Coordinator: NSObject, DataScannerViewControllerDelegate {
        let scan: Scan
        var done = false
        init(_ scan: Scan) { self.scan = scan }
        func dataScanner(_ scanner: DataScannerViewController, didAdd added: [RecognizedItem], allItems: [RecognizedItem]) {
            for item in added {
                guard !done, case .barcode(let code) = item, let text = code.payloadStringValue,
                      let url = URL(string: text), url.scheme?.lowercased() == "vein" else { continue }
                done = true
                scanner.stopScanning()
                scan.accept(url)
            }
        }
        func dataScanner(_ scanner: DataScannerViewController, becameUnavailableWithError error: DataScannerViewController.ScanningUnavailable) {
            if !done { done = true; scan.unavailable() }
        }
    }
    func makeCoordinator() -> Coordinator { Coordinator(self) }
    func makeUIViewController(context: Context) -> DataScannerViewController {
        let scanner = DataScannerViewController(recognizedDataTypes: [.barcode(symbologies: [.qr])], recognizesMultipleItems: false)
        scanner.delegate = context.coordinator
        let coordinator = context.coordinator
        DispatchQueue.main.async {
            guard !coordinator.done else { return }
            do { try scanner.startScanning() } catch {
                if !coordinator.done { coordinator.done = true; unavailable() }
            }
        }
        return scanner
    }
    func updateUIViewController(_ scanner: DataScannerViewController, context: Context) {}
    static func dismantleUIViewController(_ scanner: DataScannerViewController, coordinator: Coordinator) {
        coordinator.done = true
        scanner.delegate = nil
        scanner.stopScanning()
    }
}
