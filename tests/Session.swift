// Run by test_access.py and web.cjs. Use real UserDefaults in a private test
// directory and an in-memory stand-in for the device's Keychain.
import Foundation

protocol ObservableObject: AnyObject {}
@propertyWrapper struct Published<Value> { var wrappedValue: Value }
func CACurrentMediaTime() -> Double { ProcessInfo.processInfo.systemUptime }
final class HudModel {
    func reset() {}
    func sample(_ stats: VeinStats, shown: Int, at time: Double) {}
}
final class SoundPlayer {
    func start(_ client: OpaquePointer) {}
    func stop() {}
}
extension KeyStore {
    private static var items: [UUID: [UInt8]] = [:]
    static func randomKey() -> [UInt8]? { (0..<32).map { _ in UInt8.random(in: 0...255) } }
    static func write(_ data: Data, for id: UUID) -> Bool { items[id] = Array(data); return true }
    static func value(_ id: UUID) -> [UInt8]? { items[id] }
    static func remove(_ id: UUID) { items[id] = nil }
}

@main struct SessionTests {
    static func wait(_ message: String, seconds: Double = 4, until: () -> Bool) {
        let deadline = CACurrentMediaTime() + seconds
        while !until() {
            precondition(CACurrentMediaTime() < deadline, message)
            RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.005))
        }
    }

    static func expect(_ session: RemoteSession, _ phase: RemoteSession.Phase) {
        wait("Missing \(phase) for \(session.connection.name)") {
            session.poll()
            return session.phase == phase
        }
    }

    static func firstPicture(_ session: RemoteSession, control: Bool) {
        expect(session, .connected)
        precondition(session.activeGeneration != 0 && session.activeGeneration == session.generation)
        precondition(!session.canControl && !session.hasPicture)
        session.key(31, true) // Never deliver input before the renderer draws.
        func hasPixel(_ frame: VeinFrame) -> Bool {
            precondition(frame.width == 640 && frame.height == 480)
            return frame.pixels[0] == 0x85 && frame.pixels[1] == 0x3d && frame.pixels[2] == 0x16
        }
        wait("Missing first picture for \(session.connection.name)") {
            // Simulate a texture allocation failure on the first usable picture.
            session.uploadFrame(at: 1) { !hasPixel($0) } == .failed
        }
        session.picturePresented()
        precondition(!session.canControl && !session.hasPicture && session.diagnosis.contains("Metal"))
        precondition(session.uploadFrame(at: 1.4) { _ in fatalError("Retry too early") } == .unchanged)
        precondition(session.uploadFrame(at: 1.5, hasPixel) == .uploaded)
        precondition(!session.canControl && !session.hasPicture)
        session.picturePresented()
        precondition(session.hasPicture && session.diagnosis.isEmpty)
        precondition(session.canControl == control && session.readOnly != control)
    }

    // The browser viewer in web.cjs is the second device. Only
    // exchange test milestones over the pipes; both clients use real UDP.
    static func shareWithBrowser(_ phone: RemoteSession, version: String) {
        func signal(_ value: String) { print(value); fflush(stdout) }
        phone.open()
        firstPicture(phone, control: true)
        precondition(phone.serverVersion == version && KeyStore.value(phone.connection.id)?.count == 32)
        signal("control")
        precondition(readLine() == "take")
        expect(phone, .moved)
        phone.resume()
        precondition(phone.phase == .moved && phone.client == nil)
        phone.open(VEIN_WATCH)
        firstPicture(phone, control: false)
        precondition(phone.canRequestControl)
        signal("watching")

        // The browser lost its connection after an explicit takeover. Open
        // the saved phone first; the browser's retry must ask again.
        precondition(readLine() == "restart")
        phone.open()
        firstPicture(phone, control: true)
        signal("reconnected")
        precondition(readLine() == "revoke")
        expect(phone, .revoked)
        precondition(phone.client == nil && !phone.canControl && !phone.hasPicture)
        signal("revoked")
    }

    static func main() {
        if CommandLine.arguments.last == "--viewer" {
            let link = ProcessInfo.processInfo.environment["TEST_RUNNER_VEIN_VIEWER_LINK"]!
            let invitation = Invite(URL(string: link)!)!
            precondition(invitation.oneTime && invitation.viewOnly && invitation.connection.name == "Simulator display")
            let defaults = UserDefaults(suiteName: UUID().uuidString)!
            let row = invitation.connection
            let store = ConnectionStore(defaults: defaults)
            precondition(KeyStore.save(invitation, for: row.id))
            store.put(row)
            for _ in 0..<2 {
                let reopened = ConnectionStore(defaults: defaults)
                precondition(reopened.list == [row])
                let session = RemoteSession(reopened.list[0], store: reopened)
                session.open()
                firstPicture(session, control: false)
                precondition(!session.canRequestControl && KeyStore.value(row.id)?.count == 32)
                session.close()
            }
            let control = ProcessInfo.processInfo.environment["TEST_RUNNER_VEIN_CONTROL_LINK"]!
            let upgrade = Invite(URL(string: control)!)!
            precondition(upgrade.oneTime && !upgrade.viewOnly && upgrade.connection.sameEndpoint(as: row))
            let replacement = upgrade.proposed(replacing: row, in: store.list, read: KeyStore.value)
            precondition(replacement.replacing == row.id && KeyStore.save(upgrade, for: replacement.id))
            store.put(replacement)
            let phone = RemoteSession(replacement, store: store)
            phone.open()
            expect(phone, .busy)
            precondition(store.list.count == 1 && KeyStore.value(row.id) == nil)
            precondition(store.list[0].replacing == nil && KeyStore.value(replacement.id)?.count == 32)
            phone.open(VEIN_WATCH)
            firstPicture(phone, control: false)
            precondition(phone.canRequestControl)
            phone.open()
            expect(phone, .busy)
            phone.open(VEIN_TAKE_OVER)
            firstPicture(phone, control: true)
            phone.close()
            let saved = ConnectionStore(defaults: defaults)
            precondition(saved.list == store.list)
            let reopened = RemoteSession(saved.list[0], store: saved)
            reopened.open()
            firstPicture(reopened, control: true)
            reopened.close()
            return
        }
        let version = readLine()!
        func scan(view: Bool = false) -> Invite {
            let invite = Invite(URL(string: readLine()!)!)!
            precondition(invite.oneTime && invite.viewOnly == view && invite.connection.name == "Lab + café; A&B")
            precondition(invite.connection.host == "127.0.0.1" && invite.connection.port == Int(CommandLine.arguments[1]))
            return invite
        }
        func save(_ invitation: Invite, _ store: ConnectionStore) -> Connection {
            let row = invitation.proposed(replacing: store.list.first, in: store.list, read: KeyStore.value)
            precondition(KeyStore.save(invitation, for: row.id))
            store.put(row)
            return row
        }
        let resumingViewer = CommandLine.arguments.last == "--resume-viewer"
        let link = scan(view: resumingViewer)
        let defaults = UserDefaults(suiteName: UUID().uuidString)!
        let original = ConnectionStore(defaults: defaults)
        if CommandLine.arguments.last == "--browser" {
            let phone = RemoteSession(save(link, original), store: original)
            shareWithBrowser(phone, version: version)
            return
        }
        if CommandLine.arguments.last == "--resume" || resumingViewer {
            // The test network drops the goodbye when the phone goes to
            // the background. Its server slot stays occupied until timeout.
            let phone = RemoteSession(save(link, original), store: original)
            phone.open()
            firstPicture(phone, control: !resumingViewer)
            let key = KeyStore.value(phone.connection.id)
            var guests: [RemoteSession] = []
            if resumingViewer {
                // A fourth, manually opened viewer gets a prompt immediately.
                // The phone must wait for its own slot when it comes back.
                for i in 1...3 {
                    let store = ConnectionStore(defaults: UserDefaults(suiteName: UUID().uuidString)!)
                    let guest = RemoteSession(save(scan(view: true), store), store: store)
                    guest.open()
                    if i == 3 {
                        expect(guest, .full)
                        precondition(guest.retry == 0 && guest.client == nil)
                        precondition(KeyStore.value(guest.connection.id)?.count == 32)
                    } else {
                        firstPicture(guest, control: false)
                        guests.append(guest)
                    }
                }
            }
            phone.close()
            phone.resume()
            wait("Did not recover the session after a lost goodbye", seconds: 10) {
                phone.poll()
                return phone.phase == .connected || phone.phase == .busy || phone.phase == .full
            }
            precondition(phone.phase == .connected && phone.generation > 2 && phone.retry == 0)
            precondition(KeyStore.value(phone.connection.id) == key)
            firstPicture(phone, control: !resumingViewer)
            precondition(!phone.canRequestControl)
            for guest in guests {
                expect(guest, .connected)
                precondition(guest.generation == 1 && guest.hasPicture && !guest.canControl)
                guest.close()
            }
            phone.close()
            return
        }
        let laptopLink = scan(), guestLink = scan(view: true)
        let old = Connection(name: "Display", host: link.connection.host, port: link.connection.port)
        precondition(original.edit(old, key: String(repeating: "12", count: 32)))
        let staged = save(link, original)
        let pending = KeyStore.value(staged.id)!
        precondition(pending.count == 64 && staged.replacing == old.id)

        // The server finished the claim but the app closed before its next display refresh.
        let interrupted = RemoteSession(staged, store: original)
        interrupted.open()
        wait("Missing first claim") { vein_claimed(interrupted.client!) }
        interrupted.close()
        let saved = ConnectionStore(defaults: defaults)
        precondition(saved.list.count == 2 && KeyStore.get(old.id) != nil)
        precondition(save(link, saved) == staged && KeyStore.value(staged.id) == pending)
        let phone = RemoteSession(staged, store: saved)
        phone.open()
        var rename = staged
        rename.name = "Desk"
        precondition(saved.edit(rename, key: ""))
        firstPicture(phone, control: true)
        precondition(phone.serverVersion == version && phone.refresh() && phone.connection.name == "Desk")
        precondition(saved.list.count == 1 && phone.connection.replacing == nil && KeyStore.value(old.id) == nil)
        precondition(KeyStore.value(staged.id) == Array(pending.prefix(32)))

        // A quick trip to the background and back can race the old client's
        // receive loop. Reopen with ordinary access, never a takeover.
        for _ in 0..<3 {
            phone.close()
            phone.picturePresented()
            precondition(phone.client == nil && phone.activeGeneration == 0 && !phone.canControl && !phone.hasPicture)
            phone.resume()
            firstPicture(phone, control: true)
        }
        phone.open(VEIN_WATCH)
        firstPicture(phone, control: false)
        phone.close()
        phone.resume()
        firstPicture(phone, control: false)
        precondition(phone.canRequestControl)
        phone.open()
        firstPicture(phone, control: true)

        // The first batch ends with both Shift and the second A held down.
        // test_access.py checks the actual key releases received by the display.
        phone.paste("aA" + String(repeating: "b", count: 350))
        precondition(phone.pasting)
        phone.cancelPaste()
        precondition(!phone.pasting)
        phone.keyboardShown = true
        phone.tapModifier(.ctrl)

        let second = ConnectionStore(defaults: UserDefaults(suiteName: UUID().uuidString)!)
        let laptop = RemoteSession(save(laptopLink, second), store: second, clipboard: true)
        laptop.open()
        expect(laptop, .busy)
        precondition(laptop.client == nil && laptop.activeGeneration == 0 && KeyStore.value(laptop.connection.id)?.count == 32)
        laptop.open(VEIN_WATCH)
        firstPicture(laptop, control: false)
        precondition(laptop.canRequestControl)
        laptop.key(32, true)
        laptop.open()
        expect(laptop, .busy)
        precondition(vein_state(phone.client!) == VEIN_CONNECTED)
        laptop.open(VEIN_TAKE_OVER)
        firstPicture(laptop, control: true)
        expect(phone, .moved)
        phone.tapModifier(.shift)
        precondition(phone.activeGeneration == 0)
        precondition(phone.client == nil && !phone.canControl && !phone.hasPicture && !phone.keyboardShown && phone.sticky.isEmpty)
        phone.resume()
        precondition(phone.phase == .moved)

        let third = ConnectionStore(defaults: UserDefaults(suiteName: UUID().uuidString)!)
        let guest = RemoteSession(save(guestLink, third), store: third)
        guest.open(VEIN_TAKE_OVER)
        firstPicture(guest, control: false)
        precondition(!guest.canRequestControl)
        guest.key(33, true)

        // After the display restarts, the phone connects first. The laptop's
        // automatic retry must never repeat its earlier explicit takeover.
        print("restart")
        fflush(stdout)
        precondition(readLine() == "ready")
        phone.open()
        firstPicture(phone, control: true)
        wait("Missing disconnect", seconds: 7) {
            guest.poll()
            laptop.poll()
            return guest.phase == .lost && laptop.phase == .lost
        }
        precondition(guest.retry == 1 && laptop.retry == 1)
        precondition(guest.client == nil && laptop.client == nil)
        wait("A second controller must not be displaced during recovery", seconds: 7) {
            laptop.poll()
            return laptop.phase == .busy
        }
        precondition(laptop.generation == 6 && laptop.retry == 0)
        firstPicture(guest, control: false)
        precondition(guest.generation == 2 && guest.retry == 0 && !guest.canRequestControl)
        expect(phone, .connected)
        phone.key(35, true)
        phone.key(35, false)
        var edit = phone.connection
        edit.layout = "de"
        precondition(saved.edit(edit, key: "") && phone.refresh() && phone.layout?.id == "de" && phone.canControl)
        precondition(saved.edit(edit, key: String(repeating: "34", count: 32)))
        saved.confirmed(staged, value: pending)
        precondition(!phone.refresh() && phone.client == nil && KeyStore.value(edit.id) == Array(repeating: 0x34, count: 32))
        third.remove(guest.connection)
        precondition(!guest.refresh() && guest.client == nil && !third.edit(guest.connection, key: ""))
        laptop.close()
    }
}
