import SwiftUI
import AVFoundation
import VisionKit

@main
struct VeinApp: App {
    @StateObject private var store = ConnectionStore()
    init() { Blood.loadFonts() }
    var body: some Scene {
        WindowGroup { ConnectionsScreen().environmentObject(store).preferredColorScheme(.dark) }
    }
}

struct ConnectionsScreen: View {
    @EnvironmentObject private var store: ConnectionStore
    @Environment(\.verticalSizeClass) private var height
    @Environment(\.dynamicTypeSize) private var typeSize
    @Environment(\.scenePhase) private var scene
    @State private var open: Connection?
    @State private var editing: Connection?
    @State private var pasted: PairingLink?
    @State private var scanHint: NearbyDisplay?
    @State private var scanning = false
    @State private var cameraHelp = false
    @State private var help = false

    private var resting: Bool { open != nil || editing != nil || scanning || help || scene != .active }
    private var compact: Bool { height == .compact || typeSize.isAccessibilitySize }

    private var scanButton: some View {
        Button("Scan code", systemImage: "qrcode.viewfinder") { Task { await scan() } }
            .buttonStyle(StampButton()).accessibilityIdentifier("pair-scan")
    }

    private var pasteButton: some View {
        PasteButton(payloadType: String.self) { strings in
            pasted = PairingLink(text: strings.first ?? "")
        }
        .accessibilityLabel("Paste invitation").accessibilityIdentifier("pair-paste")
    }

    private var nearbyButton: some View {
        Button("Nearby", systemImage: "network") { help = true }
            .buttonStyle(PlainInkButton()).accessibilityIdentifier("pair-nearby")
    }

    var body: some View {
        NavigationStack {
            VStack(spacing: 0) {
                Masthead(paused: resting, size: compact ? 52 : 84, compact: compact)
                    .frame(height: height == .compact ? 92 : compact ? 150 : 240)
                ViewThatFits(in: .horizontal) {
                    HStack(spacing: 14) { scanButton; pasteButton; nearbyButton }
                    HStack(spacing: 8) { scanButton; pasteButton.labelStyle(.iconOnly); nearbyButton.labelStyle(.titleOnly) }
                    HStack(spacing: 14) { scanButton; pasteButton; nearbyButton }.labelStyle(.iconOnly)
                }
                .padding(.horizontal, 12).padding(.bottom, 8)
                List {
                    ForEach(store.list) { c in
                        Button {
                            if KeyStore.get(c.id) == nil { editing = c } else { open = c }
                        } label: { ConnectionRow(connection: c).padding(.vertical, 10).contentShape(.rect) }
                            .buttonStyle(.plain)
                            .accessibilityIdentifier("connection-\(c.name)")
                            .swipeActions {
                                Button("Delete", role: .destructive) { store.remove(c) }
                                Button("Edit") { editing = c }.tint(Color(white: 0.3))
                            }
                            .contextMenu { Button("Edit", systemImage: "pencil") { editing = c } }
                            .listRowBackground(Color.clear).listRowSeparatorTint(Blood.rule)
                            .listRowInsets(EdgeInsets(top: 0, leading: 20, bottom: 0, trailing: 20))
                    }
                }
                .listStyle(.plain).scrollContentBackground(.hidden)
                .overlay {
                    if store.list.isEmpty {
                        ScrollView { NoConnections(compact: compact).frame(maxWidth: .infinity) }
                            .defaultScrollAnchor(.center, for: .alignment)
                    }
                }
                if !compact {
                    WrittenInBlood().frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 20).padding(.vertical, 8)
                }
            }
            .ignoresSafeArea(edges: .top)
            .background { Tide(paused: resting) }
            .toolbar { Button("Add connection", systemImage: "plus") { editing = Connection() }.tint(Blood.bone) }
            .toolbarBackground(.hidden, for: .navigationBar)
            .sheet(item: $editing) { ConnectionEditor(connection: $0) }
            .sheet(isPresented: $help) {
                ConnectionHelp(pasted: $pasted, edit: { editing = $0 }, connect: { open = $0 },
                               scan: { hint in Task { await scan(hint) } })
            }
            .sheet(isPresented: $scanning) {
                NavigationStack {
                    Scan(accept: { pasted = PairingLink($0, nearby: scanHint) }, unavailable: {
                        scanning = false
                        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { cameraHelp = true }
                    })
                        .navigationTitle("Scan a Vein code")
                        .toolbar { Button("Cancel") { scanning = false } }
                }
            }
            .alert("Use Camera or paste a link", isPresented: $cameraHelp) { Button("OK") {} } message: {
                Text("Open the Camera app, point it at the computer’s Vein code and tap the link. You can also allow Camera access for Vein in Settings.")
            }
            .fullScreenCover(item: $open) { SessionScreen(connection: $0, store: store) }
        }
        .tint(Blood.hot)
        .modifier(Pairing(before: { open = nil; editing = nil; scanning = false; help = false }, pasted: $pasted) { open = $0 })
        .onAppear {
            if ProcessInfo.processInfo.environment["VEIN_OPEN"] != nil { open = store.list.first }
        }
    }

    @MainActor private func scan(_ hint: NearbyDisplay? = nil) async {
        guard DataScannerViewController.isSupported else { cameraHelp = true; return }
        let allowed = await AVCaptureDevice.requestAccess(for: .video)
        guard open == nil, editing == nil, !help else { return }
        if allowed && DataScannerViewController.isAvailable { scanHint = hint; scanning = true }
        else { cameraHelp = true }
    }
}

/// A sheet's title in the app's own letters.
extension View {
    func bloodTitle(_ title: String) -> some View {
        navigationTitle(title).navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .principal) { Text(title.uppercased()).font(.brand(20, .headline)).foregroundStyle(Blood.bone).accessibilityLabel(title) } }
    }
}

struct ConnectionEditor: View {
    @EnvironmentObject private var store: ConnectionStore
    @Environment(\.dismiss) private var dismiss
    @State var connection: Connection
    @State private var key = ""
    @State private var saveError = false

    private var keyOK: Bool { key.isEmpty ? KeyStore.get(connection.id) != nil : KeyStore.parse(key) != nil }

    var body: some View {
        NavigationStack {
            Form {
                Group {
                    Section {
                        LabeledContent("Name") { TextField("Optional", text: $connection.name) }
                        LabeledContent("Host") { TextField("10.0.0.2", text: $connection.host).keyboardType(.URL) }
                        LabeledContent("Port") { TextField("4900", value: $connection.port, format: .number.grouping(.never)).keyboardType(.numberPad) }
                    }
                    Section {
                        SecureField(KeyStore.get(connection.id) == nil ? "64 hex digits" : "Saved. Paste to replace.", text: $key)
                    } header: { Text("Key") } footer: {
                        Text(key.isEmpty || keyOK ? "Quicker: show the code on the computer and scan it with the Camera. The key stays in this iPhone's keychain." : "A key is exactly 64 hex digits.")
                            .foregroundStyle(key.isEmpty || keyOK ? Blood.dim : Blood.hot)
                    }
                    Section {
                        Picker("Keyboard layout", selection: $connection.layout) { ForEach(Layout.all) { Text($0.name).tag($0.id) } }
                    } footer: { Text("Choose the layout that the remote computer uses. You can type in any language on the iPhone.") }
                }
                .listRowBackground(Blood.raised)
            }
            .multilineTextAlignment(.trailing)
            .textInputAutocapitalization(.never)
            .autocorrectionDisabled()
            .bloodForm()
            .bloodTitle("Connection")
            .alert("Unlock Keychain and try again", isPresented: $saveError) { Button("OK") {} }
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") {
                        guard store.edit(connection, key: key) else { saveError = true; return }
                        dismiss()
                    }
                    .disabled(!Connection.validHost(connection.host.trimmingCharacters(in: .whitespaces)) || !(1...65535).contains(connection.port) || !keyOK)
                }
            }
        }
    }
}
