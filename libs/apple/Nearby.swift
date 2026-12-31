import SwiftUI
import Network

// DNS-SD provides only a suggested endpoint. The client still requires a
// confirmed invitation or a previously saved key to authenticate the display.
final class Nearby: NSObject, ObservableObject, NetServiceBrowserDelegate, NetServiceDelegate {
    @Published var found: [NearbyDisplay] = []
    @Published var message = "Looking for nearby computers…"
    @Published var network = "Checking this network…"
    private var browser: NetServiceBrowser?
    private var monitor: NWPathMonitor?
    private var services: [NetService] = []

    func start() {
        guard self.browser == nil else { return }
        let browser = NetServiceBrowser(), monitor = NWPathMonitor()
        self.browser = browser
        self.monitor = monitor
        message = "Looking for nearby computers…"
        network = "Checking this network…"
        browser.delegate = self
        browser.searchForServices(ofType: "_vein._udp.", inDomain: "local.")
        monitor.pathUpdateHandler = { [weak self, weak monitor] path in
            let kind = path.usesInterfaceType(.wifi) ? "Wi-Fi" : path.usesInterfaceType(.wiredEthernet) ? "Ethernet" :
                path.usesInterfaceType(.cellular) ? "Cellular · join the server’s Wi-Fi" : "Network connected"
            DispatchQueue.main.async {
                guard let monitor, self?.monitor === monitor else { return }
                self?.network = path.status == .satisfied ? kind : "No network connection"
            }
        }
        monitor.start(queue: DispatchQueue(label: "vein.network"))
        DispatchQueue.main.asyncAfter(deadline: .now() + 4) { [weak self, weak browser] in
            if let browser, self?.browser === browser, self?.found.isEmpty == true && self?.message.hasPrefix("Looking") == true {
                self?.message = "No displays found. Turn on discovery and allow Local Network access, or use a pairing link."
            }
        }
    }

    func stop() {
        monitor?.cancel()
        monitor = nil
        browser?.delegate = nil
        browser?.stop()
        browser = nil
        services.forEach { $0.delegate = nil; $0.stop() }
        services.removeAll()
        found.removeAll()
    }

    func netServiceBrowser(_ browser: NetServiceBrowser, didFind service: NetService, moreComing: Bool) {
        guard self.browser === browser, services.count < 64, !services.contains(where: { $0.name == service.name }),
              service.name.rangeOfCharacter(from: .controlCharacters.union(.newlines)) == nil else { return }
        services.append(service)
        service.delegate = self
        service.resolve(withTimeout: 5)
    }

    func netServiceBrowser(_ browser: NetServiceBrowser, didRemove service: NetService, moreComing: Bool) {
        guard self.browser === browser else { return }
        for item in services where item.name == service.name { item.delegate = nil; item.stop() }
        services.removeAll { $0.name == service.name }
        found.removeAll { $0.id == service.name }
        if found.isEmpty { message = "No displays nearby. Turn on discovery or use a pairing link." }
    }

    func netServiceBrowser(_ browser: NetServiceBrowser, didNotSearch errorDict: [String: NSNumber]) {
        message = "Unable to browse. Allow Local Network access in Settings, then try again."
    }

    func netServiceDidResolveAddress(_ service: NetService) {
        guard (1...65535).contains(service.port),
              services.contains(where: { $0 === service }) else { return }
        let txt = service.txtRecordData().map { NetService.dictionary(fromTXTRecord: $0) }
        let binding = txt?["address"].flatMap { String(data: $0, encoding: .utf8) } ?? ""
        let version = txt?["version"].flatMap { String(data: $0, encoding: .utf8) } ?? ""
        guard let display = NearbyDisplay(name: service.name, port: service.port, hostName: service.hostName,
                                          addresses: service.addresses ?? [], binding: binding, version: version) else { return }
        found.removeAll { $0.id == service.name }
        found.append(display)
        found.sort { $0.id.localizedStandardCompare($1.id) == .orderedAscending }
    }
}

struct ConnectionHelp: View {
    @Environment(\.dismiss) private var dismiss
    @EnvironmentObject private var store: ConnectionStore
    @StateObject private var nearby = Nearby()
    @State private var result = ""
    @State private var checking = false
    @Binding var pasted: PairingLink?
    let edit: (Connection) -> Void
    let connect: (Connection) -> Void
    var scan: ((NearbyDisplay) -> Void)?
    private var installed: String { Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String ?? "dev" }

    private func afterDismiss(_ action: @escaping () -> Void) {
        dismiss()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.4, execute: action)
    }

    @ViewBuilder private func actions(for host: NearbyDisplay) -> some View {
        if let row = host.saved(in: store.list), let value = KeyStore.value(row.id) {
            let action = value.count == 64 || row.replacing != nil ? "Finish pairing" : row.viewOnly == true ? "View saved" : "Connect saved"
            Button("\(action) · \(row.address)") { afterDismiss { connect(row) } }
        }
        Text("Choose Pair a device on \(host.id). Confirm the address in the private invitation before connecting.")
            .font(.callout)
        #if os(iOS)
        if let scan {
            Button("Scan code", systemImage: "qrcode.viewfinder") { afterDismiss { scan(host) } }
        }
        PasteButton(payloadType: String.self) { strings in
            pasted = PairingLink(text: strings.first ?? "", nearby: host)
        }.accessibilityLabel("Paste invitation")
        #else
        Button("Paste invitation") {
            pasted = PairingLink(text: NSPasteboard.general.string(forType: .string) ?? "", nearby: host)
        }
        #endif
        Button("Enter a shared key manually") { afterDismiss { edit(host.suggestion) } }
    }

    var body: some View {
        NavigationStack {
            Form {
                Section("Nearby · \(nearby.network)") {
                    if nearby.found.isEmpty { Text(nearby.message).foregroundStyle(Blood.dim) }
                    ForEach(nearby.found) { host in
                        DisclosureGroup {
                            actions(for: host)
                        } label: {
                            VStack(alignment: .leading) {
                                Text(host.id).lineLimit(1)
                                Text("\(host.host) · UDP \(String(host.port)) \(host.version)").font(.caption).foregroundStyle(Blood.dim)
                            }
                        }
                    }
                }
                Section("Pair a device") {
                    Text("On the computer, choose Pair a device. Use a new code for each phone or laptop. Scan it with Camera or paste the private link here. Connect within five minutes.")
                    Text("Discovery finds addresses only. Check the computer’s name and address before pairing.")
                }
                Section("Troubleshooting") {
                    Text("Keep both devices on the same trusted LAN. Check that sharing is enabled, screen recording is allowed, and the server’s UDP port is open to the LAN.")
                    Text("For a VM, run vein doctor VM on the host. Fully shut down and start the VM to apply server updates.")
                }
                Section("Vein \(installed)") {
                    Button(checking ? "Checking…" : "Check for updates") { Task { await check() } }.disabled(checking)
                    if !result.isEmpty { Text(result) }
                    Link("Downloads and setup", destination: URL(string: "https://blooddownunder.dev/vein/#downloads")!)
                }
            }
            .formStyle(.grouped).bloodForm()
            .navigationTitle("Nearby and help")
            .toolbar { Button("Done") { dismiss() } }
        }
        #if os(macOS)
        .frame(width: 520, height: 560)
        #endif
        .onAppear { nearby.start() }.onDisappear { nearby.stop() }
    }

    @MainActor private func check() async {
        checking = true
        defer { checking = false }
        do {
            let url = URL(string: "https://api.github.com/repos/blooddownunder/vein/releases/latest")!
            let (data, response) = try await URLSession.shared.data(for: URLRequest(url: url, timeoutInterval: 8))
            struct Release: Decodable { let tag_name: String }
            let tag = try JSONDecoder().decode(Release.self, from: data).tag_name
            guard (response as? HTTPURLResponse)?.statusCode == 200, tag.range(of: #"^v\d+\.\d+\.\d+$"#, options: .regularExpression) != nil
            else { throw URLError(.badServerResponse) }
            let version = String(tag.dropFirst())
            result = installed.compare(version, options: .numeric) == .orderedAscending
                ? "Vein \(version) is available. Use Downloads or TestFlight to update." : "You’re up to date."
        } catch { result = "Couldn’t reach GitHub. Check your network and try again." }
    }
}
