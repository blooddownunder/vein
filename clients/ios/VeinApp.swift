import SwiftUI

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
    @Environment(\.scenePhase) private var scene
    @State private var open: Connection?
    @State private var editing: Connection?

    private var resting: Bool { open != nil || editing != nil || scene != .active }

    var body: some View {
        NavigationStack {
            VStack(spacing: 0) {
                Masthead(paused: resting, size: height == .compact ? 52 : 84)
                    .frame(height: height == .compact ? 170 : 330)
                List {
                    ForEach(store.list) { c in
                        Button { open = c } label: { ConnectionRow(connection: c).padding(.vertical, 10).contentShape(.rect) }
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
                .overlay { if store.list.isEmpty { NoConnections() } }
                WrittenInBlood().frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 20).padding(.vertical, 8)
            }
            .ignoresSafeArea(edges: .top)
            .background { Tide(paused: resting) }
            .toolbar { Button("Add connection", systemImage: "plus") { editing = Connection() }.tint(Blood.bone) }
            .toolbarBackground(.hidden, for: .navigationBar)
            .sheet(item: $editing) { ConnectionEditor(connection: $0) }
            .fullScreenCover(item: $open) { SessionScreen(connection: $0) }
        }
        .tint(Blood.hot)
        .modifier(Pairing(before: { open = nil; editing = nil }) { open = $0 })
        .onAppear {
            if ProcessInfo.processInfo.environment["VEIN_OPEN"] != nil { open = store.list.first }
        }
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
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") {
                        connection.host = connection.host.trimmingCharacters(in: .whitespaces)
                        if !key.isEmpty { KeyStore.set(key, for: connection.id) }
                        store.put(connection)
                        dismiss()
                    }
                    .disabled(connection.host.isEmpty || !(1...65535).contains(connection.port) || !keyOK)
                }
            }
        }
    }
}
