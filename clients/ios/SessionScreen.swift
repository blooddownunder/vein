import SwiftUI

struct SessionScreen: View {
    @StateObject private var session: RemoteSession
    @Environment(\.dismiss) private var dismiss
    @Environment(\.scenePhase) private var scene
    @State private var allShortcuts = false
    @State private var help = false

    private var ready: Bool { session.phase == .connected && session.hasPicture }
    private let automaticHelp = ProcessInfo.processInfo.environment["VEIN_OPEN"] == nil
    private var helpKey: String { session.readOnly ? "helped.view" : "helped" }

    init(connection: Connection, store: ConnectionStore) { _session = StateObject(wrappedValue: RemoteSession(connection, store: store)) }

    var body: some View {
        ZStack {
            RemoteViewHost(session: session).ignoresSafeArea()
            SessionCover(session: session, noAnswer: "Check that sharing is on, this iPhone is on the same network, and Local Network is on for Vein in Settings.") { leave() }
                .ignoresSafeArea().allowsHitTesting(!ready)
            if ready { GeometryReader { g in
                let wide = g.size.width > g.size.height || g.size.height < 330
                SessionBar(session: session, vertical: wide, short: g.size.height < 330, allShortcuts: $allShortcuts, help: $help) { leave() }
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: wide ? .trailing : .bottom)
                    .padding(wide ? .trailing : .bottom, 6)
            } }
            if session.bandwidthHud || session.pictureHud, session.phase == .connected {
                Huds(model: session.hud, bandwidth: session.bandwidthHud, picture: session.pictureHud)
                    .frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading).padding(8)
            }
        }
        .overlay(alignment: .top) {
            if session.readOnly && session.phase == .connected {
                Note { Label("View only", systemImage: "eye").accessibilityIdentifier("view-only") }.fixedSize().padding(8)
            } else if session.pasting {
                Note {
                    ProgressView().tint(Blood.hot)
                    Text("Pasting…")
                    Button("Cancel") { session.cancelPaste() }.foregroundStyle(Blood.hot)
                }
                .fixedSize().padding(8)
            }
        }
        .background(.black)
        .sensoryFeedback(trigger: session.phase) { _, now in Self.feel(now) }
        .statusBarHidden()
        .persistentSystemOverlays(.hidden)
        .defersSystemGestures(on: .all)
        .sheet(isPresented: $allShortcuts) { ShortcutList { s in session.send(s) } }
        .sheet(isPresented: $help) { GestureHelp(mode: session.pointerMode, readOnly: session.readOnly, canRequestControl: session.canRequestControl) }
        .onAppear {
            UIApplication.shared.isIdleTimerDisabled = true
            session.open()
            #if DEBUG
            debugTyping()
            #endif
        }
        .onChange(of: ready) { _, ready in
            guard ready else { help = false; allShortcuts = false; return }
            if automaticHelp && !UserDefaults.standard.bool(forKey: helpKey) { help = true }
        }
        .onChange(of: help) { _, showing in
            // A dropped connection can close the sheet before the user sees it.
            if !showing && ready && automaticHelp { UserDefaults.standard.set(true, forKey: helpKey) }
        }
        .onDisappear {
            UIApplication.shared.isIdleTimerDisabled = false
            session.close()
        }
        .onChange(of: scene) { _, now in
            if now == .background { session.close() }
            if now == .active, session.client == nil { session.resume() }
        }
    }

    private static func feel(_ p: RemoteSession.Phase) -> SensoryFeedback? {
        switch p {
        case .connected: .impact(weight: .heavy)
        case .lost, .failed: .error
        default: nil
        }
    }

    private func leave() {
        session.close()
        dismiss()
    }

    #if DEBUG
    /// Tests type through the same path as the iOS keyboard: VEIN_TYPE holds the text.
    private func debugTyping() {
        guard let text = ProcessInfo.processInfo.environment["VEIN_TYPE"] else { return }
        Task { @MainActor in
            while session.phase != .connected { try? await Task.sleep(for: .milliseconds(200)) }
            try? await Task.sleep(for: .seconds(2))
            for part in text.components(separatedBy: "␞") {
                if part.hasPrefix("!"), let s = Shortcut.find(String(part.dropFirst())) { session.send(s) } else { session.type(part) }
                try? await Task.sleep(for: .seconds(1.5))
            }
        }
    }
    #endif
}

struct SessionBar: View {
    @ObservedObject var session: RemoteSession
    let vertical: Bool, short: Bool
    @Binding var allShortcuts: Bool
    @Binding var help: Bool
    let leave: () -> Void
    @AppStorage("barOpen") private var open = true

    var body: some View {
        let row = vertical ? AnyLayout(VStackLayout(spacing: 2)) : AnyLayout(HStackLayout(spacing: 2))
        row {
            if open {
                if !session.readOnly { inputControls }
                if !short {
                    if !session.readOnly {
                        button(session.pointerMode == .trackpad ? "cursorarrow" : "hand.point.up.left", session.pointerMode == .trackpad ? "Trackpad mode" : "Touch mode") {
                            session.pointerMode = session.pointerMode == .trackpad ? .touch : .trackpad
                        }
                    }
                    button(session.zoomed ? "minus.magnifyingglass" : "plus.magnifyingglass", session.zoomed ? "Fit screen" : "Zoom in") { session.toggleZoom() }
                }
                Menu {
                    if !session.serverVersion.isEmpty { Text("Server \(session.serverVersion)") }
                    if !session.readOnly && !session.serverVersion.isEmpty {
                        Button("Switch to view only", systemImage: "eye") { session.open(VEIN_WATCH) }
                    } else if session.canRequestControl {
                        Button("Request control", systemImage: "cursorarrow") { session.open() }
                    }
                    if !session.readOnly {
                        Toggle("Two fingers always turn the wheel", systemImage: "scroll", isOn: $session.twoFingerWheel)
                    }
                    Toggle("Sound", systemImage: "speaker.wave.2", isOn: $session.soundOn)
                    Section("Live panels") {
                        Toggle("Bandwidth", systemImage: "chart.xyaxis.line", isOn: $session.bandwidthHud)
                        Toggle("Compression and fps", systemImage: "speedometer", isOn: $session.pictureHud)
                    }
                    Button("Gestures", systemImage: "hand.draw") { help = true }
                    Divider()
                    Button("Disconnect", systemImage: "xmark", role: .destructive, action: leave)
                } label: { icon("ellipsis") }
                .accessibilityLabel("More")
            }
            if !short || !open {
                Button { withAnimation(.snappy) { open.toggle() } } label: {
                    if open { icon(vertical ? "chevron.right" : "chevron.down") } else { DropShape().fill(Blood.red).frame(height: 27).frame(width: 44, height: 44).contentShape(.rect) }
                }
                .buttonStyle(.plain).accessibilityLabel(open ? "Hide toolbar" : "Show toolbar")
            }
        }
        .padding(3)
        .foregroundStyle(Blood.bone)
        .glassEffect(.regular.tint(Color(red: 0.30, green: 0.02, blue: 0.06).opacity(0.62)).interactive(), in: .capsule)
        .opacity(open ? 1 : 0.75)
    }

    @ViewBuilder private var inputControls: some View {
        button(session.keyboardShown ? "keyboard.chevron.compact.down" : "keyboard", session.keyboardShown ? "Hide keyboard" : "Show keyboard") { session.keyboardShown.toggle() }
        Menu {
            ForEach(Shortcut.pinned, id: \.self) { group in
                Section { ForEach(group) { s in Button { session.send(s) } label: { Text(s.title); Text(s.label) } } }
            }
            Menu("Workspace") { ForEach(1..<6) { n in if let s = Shortcut.find("Switch to workspace \(n)") { Button("\(n)") { session.send(s) } } } }
            Button("All shortcuts…", systemImage: "magnifyingglass") { allShortcuts = true }
        } label: { icon("command") }
        .accessibilityLabel("Omarchy shortcuts")
        PasteButton(payloadType: String.self) { texts in
            let t = texts.joined(separator: "\n")
            Task { @MainActor in session.paste(t) }
        }
        .labelStyle(.iconOnly).buttonBorderShape(.circle).tint(Color(red: 0.42, green: 0.05, blue: 0.11)).frame(width: 44, height: 44)
    }

    private func icon(_ name: String) -> some View { Image(systemName: name).font(.system(size: 18, weight: .medium)).frame(width: 44, height: 44).contentShape(.rect) }
    private func button(_ name: String, _ label: String, _ action: @escaping () -> Void) -> some View {
        Button(action: action) { icon(name) }.buttonStyle(.plain).accessibilityLabel(label)
    }
}

struct ShortcutList: View {
    let send: (Shortcut) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var search = ""

    private var shown: [Shortcut] {
        search.isEmpty ? Shortcut.all : Shortcut.all.filter { $0.title.localizedCaseInsensitiveContains(search) || $0.label.localizedCaseInsensitiveContains(search) }
    }

    var body: some View {
        NavigationStack {
            List(shown) { s in
                Button {
                    dismiss()
                    send(s)
                } label: {
                    HStack {
                        Text(s.title).foregroundStyle(Blood.bone)
                        Spacer()
                        Text(s.label).font(.blood(13, .footnote)).foregroundStyle(Blood.hot)
                    }
                }
                .listRowBackground(Color.clear).listRowSeparatorTint(Blood.rule)
            }
            .listStyle(.plain).bloodForm()
            .searchable(text: $search, placement: .navigationBarDrawer(displayMode: .always))
            .bloodTitle("Omarchy shortcuts")
            .toolbar { Button("Done") { dismiss() } }
        }
    }
}

struct GestureHelp: View {
    let mode: PointerMode
    let readOnly: Bool
    let canRequestControl: Bool
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            List {
                if readOnly {
                    Section("View only") {
                        row("Pinch", "Zoom in or out. Drag with one or two fingers to move the view while zoomed in.")
                        row("Pointer", "Follow the remote pointer. Your taps, keys and clipboard stay on this iPhone.")
                        if canRequestControl {
                            row("Request control", "Choose More → Request control. If another device has control, you can keep watching or take over.")
                        }
                    }
                } else {
                    controlHelp
                }
            }
            .bloodForm()
            .bloodTitle("Gestures")
            .toolbar { Button("Done") { dismiss() } }
        }
        .presentationDetents([.medium, .large])
    }

    @ViewBuilder private var controlHelp: some View {
        Section(mode == .trackpad ? "Trackpad mode" : "Touch mode") {
            if mode == .trackpad {
                row("One finger", "Move the pointer")
                row("Tap", "Click")
                row("Tap, then drag", "Drag")
            } else {
                row("Tap", "Click where you tap")
                row("One finger", "Move the view, or scroll when it fits")
            }
            row("Two-finger tap", "Right click")
            row("Hold", "Right click. Move while you hold to drag.")
        }
        Section("View") {
            row("Pinch", "Zoom")
            row("Two fingers", "Move the view when zoomed in, scroll when it fits")
            row("Three fingers", "Always scroll")
        }
        Section("Keyboard") {
            row("Super, Ctrl, Alt, Shift", "Tap for the next key. Tap twice to lock.")
            row("Paste", "The clipboard button types this iPhone’s clipboard on the remote computer. New lines press Return.")
            row("Hardware keyboard", "Command is Super. iOS keeps a few keys, such as Command + Space, for itself. Use the shortcuts button for those.")
        }
    }

    private func row(_ a: String, _ b: String) -> some View {
        VStack(alignment: .leading, spacing: 3) { Text(a).font(.bloodBold(16)).foregroundStyle(Blood.bone); Text(b).font(.blood(14, .subheadline)).foregroundStyle(Blood.dim) }
            .listRowBackground(Blood.raised)
    }
}
