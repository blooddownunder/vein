import SwiftUI

@main
struct VeinMacApp: App {
    @StateObject private var store = ConnectionStore()
    @FocusedObject private var session: RemoteSession?
    @FocusedValue(\.sessionActions) private var actions

    init() {
        Blood.loadFonts()
        // The installer runs the app once like this, to save the key that ConnectionStore just read.
        if ProcessInfo.processInfo.environment["VEIN_IMPORT"] != nil {
            _ = ConnectionStore()
            exit(Connection.preset.flatMap { KeyStore.get($0.id) } == nil ? 1 : 0)
        }
    }

    var body: some Scene {
        Window("Vein", id: "connections") { ConnectionList().environmentObject(store) }
            .handlesExternalEvents(matching: ["*"])
            .defaultSize(width: 560, height: 520).windowStyle(.hiddenTitleBar).windowBackgroundDragBehavior(.enabled)
        WindowGroup("Remote screen", id: "session", for: UUID.self) { $id in
            if let id { SessionDestination(id: id, store: store) }
        }
        .defaultSize(width: 1280, height: 772)
        .restorationBehavior(.disabled)
        .commands {
            CommandMenu("Remote") { if let session, let actions { SessionMenu(session: session, actions: actions) } else { Text("Not connected") } }
        }
    }
}

struct SessionActions {
    let clipboard: MacClipboard
    let actualSize: () -> Void
    let disconnect: () -> Void
}
extension FocusedValues { @Entry var sessionActions: SessionActions? }

/// The same choices for the menu bar and the window's toolbar.
struct SessionMenu: View {
    @ObservedObject var session: RemoteSession
    let actions: SessionActions
    @AppStorage("systemKeys") private var systemKeys = true
    @AppStorage("clipboard") private var clipboard = true

    var body: some View {
        if !session.serverVersion.isEmpty { Text("Server \(session.serverVersion)") }
        if session.readOnly {
            Label("View only", systemImage: "eye")
            if session.canRequestControl {
                Button("Request Control") { session.open() }
            }
        }
        else if !session.serverVersion.isEmpty && session.phase == .connected {
            Button("Switch to View Only") { session.open(VEIN_WATCH) }
        }
        Toggle("Sound", isOn: $session.soundOn)
        Toggle("Share Clipboard", isOn: Binding { clipboard } set: { clipboard = $0; actions.clipboard.on = $0 }).disabled(session.readOnly)
        Toggle("Send Mac Shortcuts to the VM", isOn: Binding { systemKeys && AXIsProcessTrusted() } set: {
            systemKeys = $0
            if $0 { askForKeys() }
        }).disabled(session.readOnly)
        Divider()
        Toggle("Bandwidth Panel", isOn: $session.bandwidthHud)
        Toggle("Compression and fps Panel", isOn: $session.pictureHud)
        Divider()
        Button("Type Clipboard as Keys") { if let t = NSPasteboard.general.string(forType: .string) { session.paste(t) } }.disabled(!session.canControl)
        Button("Actual Size", action: actions.actualSize)
        Button("Full Screen (⌃⌥F)") { NSApp.keyWindow?.toggleFullScreen(nil) }
        Button("Disconnect (⌃⌥Q)", action: actions.disconnect)
    }
}

/// Opens macOS's own question. The permission counts from the next time the window gets the keys.
func askForKeys() {
    _ = AXIsProcessTrustedWithOptions([kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary)
}

struct ConnectionList: View {
    @EnvironmentObject private var store: ConnectionStore
    @Environment(\.openWindow) private var openWindow
    @State private var editing: Connection?
    @State private var selected: UUID?
    @State private var pasted: PairingLink?
    @State private var help = false

    private func connect(_ c: Connection) {
        // SwiftUI brings an existing window forward without calling onAppear.
        store.reopen.send(c.id)
        openWindow(value: c.id)
    }

    var body: some View {
        VStack(spacing: 0) {
            Masthead(paused: editing != nil || help).frame(height: 220)
            List(store.list, selection: $selected) { c in
                HStack(spacing: 0) {
                    if KeyStore.get(c.id) == nil { Button { editing = c } label: { ConnectionRow(connection: c).contentShape(.rect) }.accessibilityHint("Opens its settings") }
                    else { Button { connect(c) } label: { ConnectionRow(connection: c).contentShape(.rect) } }
                }
                .buttonStyle(.plain).padding(.vertical, 10).padding(.horizontal, 10)
                .listRowSeparatorTint(Blood.rule)
                .contextMenu {
                    Button("Edit…") { editing = c }
                    Button("Delete", role: .destructive) { store.remove(c) }
                }
            }
            .listStyle(.plain).scrollContentBackground(.hidden)
            .contextMenu(forSelectionType: UUID.self) { _ in } primaryAction: { ids in
                for c in store.list where ids.contains(c.id) { if KeyStore.get(c.id) == nil { editing = c } else { connect(c) } }
            }
            .overlay { if store.list.isEmpty { NoConnections() } }
            HStack {
                Button("Paste invitation") {
                    pasted = PairingLink(text: NSPasteboard.general.string(forType: .string) ?? "")
                }.buttonStyle(StampButton())
                Button("Nearby and help") { help = true }.buttonStyle(PlainInkButton())
                Spacer()
                Button("Add connection") { editing = Connection() }.buttonStyle(PlainInkButton())
            }
            .padding(.leading, 20).padding(.trailing, 8).padding(.vertical, 8)
            .overlay(alignment: .top) { Rectangle().fill(Blood.rule).frame(height: 1) }
        }
        .ignoresSafeArea(edges: .top)
        .background { Tide(paused: editing != nil) }
        .frame(minWidth: 540, minHeight: 460)
        .tint(Blood.hot).preferredColorScheme(.dark)
        .sheet(item: $editing) { ConnectionForm(connection: $0) }
        .sheet(isPresented: $help) {
            ConnectionHelp(pasted: $pasted, edit: { editing = $0 }, connect: connect)
        }
        .modifier(Pairing(before: { editing = nil; help = false }, pasted: $pasted, added: connect))
        .onAppear {
            #if DEBUG
            Snapshot.look()
            #endif
            if ProcessInfo.processInfo.environment["VEIN_OPEN"] != nil, let c = store.list.first { openWindow(value: c.id) }
        }
    }
}

struct ConnectionForm: View {
    @EnvironmentObject private var store: ConnectionStore
    @Environment(\.dismiss) private var dismiss
    @State var connection: Connection
    @State private var key = ""
    @State private var choosing = false
    @State private var invalidPaste = false
    @State private var saveError = false

    private var keyOK: Bool { key.isEmpty ? KeyStore.get(connection.id) != nil : KeyStore.parse(key) != nil }

    var body: some View {
        Form {
            TextField("Name", text: $connection.name, prompt: Text("Optional"))
            TextField("Host", text: $connection.host, prompt: Text("10.0.0.2"))
            TextField("Port", value: $connection.port, format: .number.grouping(.never))
            HStack {
                SecureField("Key", text: $key, prompt: Text(KeyStore.get(connection.id) == nil ? "64 hex digits" : "Saved"))
                Button("Paste Key") {
                    guard let text = NSPasteboard.general.string(forType: .string), KeyStore.parse(text) != nil else {
                        invalidPaste = true
                        return
                    }
                    key = text.trimmingCharacters(in: .whitespacesAndNewlines)
                }
                Button("Choose File…") { choosing = true }
            }
            if !key.isEmpty, !keyOK { Text("A key is exactly 64 hex digits.").foregroundStyle(Blood.hot) }
            Picker("VM's keyboard layout", selection: $connection.layout) { ForEach(Layout.all) { Text($0.name).tag($0.id) } }
        }
        .formStyle(.grouped).bloodForm()
        .alert("Unlock Keychain and try again", isPresented: $saveError) { Button("OK") {} }
        .frame(width: 500)
        .alert("No valid key on the clipboard", isPresented: $invalidPaste) {
            Button("OK") {}
        } message: {
            Text("Copy the 64 hex digits of the pairing key, then click Paste Key again.")
        }
        .fileImporter(isPresented: $choosing, allowedContentTypes: [.data]) { r in
            if let u = try? r.get(), let t = try? String(contentsOf: u, encoding: .utf8) { key = t.trimmingCharacters(in: .whitespacesAndNewlines) }
        }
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

private struct SessionDestination: View {
    let id: UUID
    @ObservedObject var store: ConnectionStore
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        if let c = store.list.first(where: { $0.id == id }) {
            SessionWindow(connection: c, store: store)
        } else {
            // The row was deleted or its replacement authenticated.
            Color.clear.onAppear { dismiss() }
        }
    }
}

struct SessionWindow: View {
    let connection: Connection
    let store: ConnectionStore
    @StateObject private var session: RemoteSession
    @State private var clipboard = MacClipboard()
    @State private var window: NSWindow?
    @State private var keysTip = MacSettings.systemKeys && !AXIsProcessTrusted() && !UserDefaults.standard.bool(forKey: "keysTip")
    @Environment(\.dismiss) private var dismiss

    init(connection: Connection, store: ConnectionStore) {
        self.connection = connection
        self.store = store
        _session = StateObject(wrappedValue: RemoteSession(connection, store: store, clipboard: true))
    }

    private var actions: SessionActions { SessionActions(clipboard: clipboard, actualSize: actualSize, disconnect: { dismiss() }) }

    var body: some View {
        ZStack {
            Color.black
            MacViewHost(session: session, clipboard: clipboard) { dismiss() }
            SessionCover(session: session, noAnswer: "Check that sharing is on, and that Local Network is on for Vein in System Settings, Privacy & Security.") { dismiss() }
                .allowsHitTesting(session.phase != .connected || !session.hasPicture)
            if session.bandwidthHud || session.pictureHud, session.phase == .connected {
                Huds(model: session.hud, bandwidth: session.bandwidthHud, picture: session.pictureHud)
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading).padding(10)
            }
        }
        .overlay(alignment: .bottom) { if keysTip, session.canControl { tip } }
        .overlay(alignment: .top) {
            if session.readOnly && session.phase == .connected {
                Note { Label("View only", systemImage: "eye") }.padding(8)
            } else if session.pasting {
                Note { ProgressView().controlSize(.small); Text("Typing…"); Button("Cancel") { session.cancelPaste() }.buttonStyle(.plain).foregroundStyle(Blood.hot) }.padding(8)
            }
        }
        .background(WindowFinder(window: $window))
        .navigationTitle(session.connection.name.isEmpty ? session.connection.host : session.connection.name)
        .toolbar {
            Menu("Omarchy shortcuts", systemImage: "command") {
                ForEach(Shortcut.pinned, id: \.self) { group in Section { ForEach(group) { s in Button("\(s.title)   \(s.label)") { session.send(s) } } } }
            }.disabled(!session.canControl)
            Menu("Options", systemImage: "ellipsis.circle") { SessionMenu(session: session, actions: actions) }
        }
        .toolbarBackground(Color(red: 0.13, green: 0.025, blue: 0.045), for: .windowToolbar).toolbarBackgroundVisibility(.visible, for: .windowToolbar)
        .windowToolbarFullScreenVisibility(.onHover)
        .focusedSceneObject(session)
        .focusedSceneValue(\.sessionActions, actions)
        .preferredColorScheme(.dark)
        .onAppear { session.open(); Snapshot.start(session) { window } }
        .onChange(of: connection) { _, _ in
            if !session.refresh() { dismiss() }
        }
        .onReceive(store.reopen) { id in
            guard id == connection.id, session.phase != .connected, session.phase != .connecting else { return }
            session.open()
        }
        .onDisappear { session.close() }
    }

    /// One guest pixel on one pixel of the display.
    private func actualSize() {
        guard let window, let size = session.guestSize else { return }
        let s = window.backingScaleFactor, bar = (window.contentView?.frame.height ?? 0) - window.contentLayoutRect.height
        window.setContentSize(NSSize(width: size.width / s, height: size.height / s + bar))
    }

    private var tip: some View {
        Note {
            Text("⌘Space and ⌘Tab still go to your Mac. To send them to the VM, allow Vein under Accessibility.").fixedSize(horizontal: false, vertical: true)
            Button("Allow…") { askForKeys(); hideTip() }.buttonStyle(StampButton())
            Button("Not now") { hideTip() }.buttonStyle(PlainInkButton())
        }
        .padding(16).frame(maxWidth: 720)
    }

    private func hideTip() {
        UserDefaults.standard.set(true, forKey: "keysTip")
        keysTip = false
    }
}

struct WindowFinder: NSViewRepresentable {
    @Binding var window: NSWindow?
    func makeNSView(context: Context) -> NSView {
        let v = NSView()
        DispatchQueue.main.async { window = v.window; v.window?.collectionBehavior.insert(.fullScreenPrimary) }
        return v
    }
    func updateNSView(_ v: NSView, context: Context) {}
}
