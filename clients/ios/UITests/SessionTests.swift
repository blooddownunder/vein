import XCTest

/// Runs against the live VM. Set TEST_RUNNER_VEIN_KEY to its key.
final class SessionTests: XCTestCase {
    private func shot(_ name: String) {
        let a = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        a.name = name
        a.lifetime = .keepAlways
        add(a)
    }

    /// The app shows some labels in capitals, and then they are in capitals here too.
    private func button(_ app: XCUIApplication, _ label: String) -> XCUIElement {
        app.buttons.matching(NSPredicate(format: "label ==[c] %@", label)).firstMatch
    }

    func testSession() throws {
        let app = XCUIApplication()
        app.launchEnvironment["VEIN_KEY"] = try XCTUnwrap(ProcessInfo.processInfo.environment["VEIN_KEY"])
        app.launchEnvironment["VEIN_TYPE"] = ProcessInfo.processInfo.environment["VEIN_TYPE"]
        app.launch()
        shot("1-list")
        app.buttons.matching(NSPredicate(format: "identifier BEGINSWITH 'connection-'")).firstMatch.tap()
        if app.buttons["Done"].waitForExistence(timeout: 3) { shot("2-help"); app.buttons["Done"].tap() }
        let screen = app.descendants(matching: .any)["remote"]
        XCTAssert(screen.waitForExistence(timeout: 5))
        sleep(12)
        XCTAssertFalse(button(app, "cancel").exists, "still connecting")
        XCTAssertFalse(button(app, "reconnect").exists, "connection failed")
        shot("3-portrait")
        XCUIDevice.shared.orientation = .landscapeLeft
        sleep(2)
        shot("4-landscape")
        screen.pinch(withScale: 2.5, velocity: 2)
        sleep(1)
        XCTAssert(app.buttons["Fit screen"].exists, "pinch did not zoom")
        shot("5-zoomed")
        screen.swipeLeft()
        screen.swipeUp()
        sleep(1)
        shot("6-pointer-moved")
        app.buttons["Show keyboard"].tap()
        sleep(2)
        shot("7-keyboard")
        app.buttons["Hide keyboard"].tap()
        app.buttons["Fit screen"].tap()
        sleep(1)
        XCTAssert(app.buttons["Zoom in"].exists)
        app.buttons["Omarchy shortcuts"].tap()
        sleep(1)
        shot("8-menu")
        app.buttons.matching(NSPredicate(format: "label CONTAINS 'Omarchy menu'")).firstMatch.tap()
        sleep(2)
        shot("9-omarchy-menu")
        XCUIDevice.shared.orientation = .portrait
    }

    /// Links as the code on a computer has them. Needs no server.
    func testPairing() {
        let app = XCUIApplication(), key = String(repeating: "07", count: 32)
        app.launch()
        scan(app, URL(string: "vein://192.0.2.7:4901?name=Living%20room%20PC&key=\(key)")!)
        XCTAssert(app.alerts["Add Living room PC?"].waitForExistence(timeout: 5))
        shot("1-ask")
        app.alerts.buttons["Cancel"].tap()
        XCTAssertFalse(app.buttons["connection-Living room PC"].exists, "added without a yes")
        scan(app, URL(string: "vein://192.0.2.7:4901?name=Living%20room%20PC&key=\(key)")!)
        app.alerts.buttons["Add and connect"].tap()
        if app.buttons["Done"].waitForExistence(timeout: 3) { app.buttons["Done"].tap() }   // the first session explains the gestures
        XCTAssert(button(app, "cancel").waitForExistence(timeout: 5), "does not connect")
        shot("2-connecting")
        // Again while a session is open: the same computer gets the new key, not a second entry.
        scan(app, URL(string: "vein://192.0.2.7:4901?name=Other&key=\(key)")!)
        XCTAssert(app.alerts["Replace the key of Living room PC?"].waitForExistence(timeout: 5))
        shot("3-replace")
        app.alerts.buttons["Cancel"].tap()
        XCTAssertEqual(app.buttons.matching(identifier: "connection-Living room PC").count, 1)
        scan(app, URL(string: "vein://192.0.2.7?key=12")!)
        XCTAssert(app.alerts["This code does not work"].waitForExistence(timeout: 5))
        app.alerts.buttons["OK"].tap()
        shot("4-list")
    }

    /// Opens a link, and says yes when iOS asks.
    private func scan(_ app: XCUIApplication, _ url: URL) {
        app.open(url)
        let yes = XCUIApplication(bundleIdentifier: "com.apple.springboard").buttons["Open"]
        if yes.waitForExistence(timeout: 3) { yes.tap() }
    }

    /// Pastes whatever is on the simulator's clipboard. The caller checks what arrived in the VM.
    func testPaste() throws {
        let app = XCUIApplication()
        app.launchEnvironment["VEIN_KEY"] = try XCTUnwrap(ProcessInfo.processInfo.environment["VEIN_KEY"])
        app.launchEnvironment["VEIN_OPEN"] = "1"
        app.launch()
        XCTAssert(app.descendants(matching: .any)["remote"].waitForExistence(timeout: 5))
        sleep(6)
        app.buttons["Paste"].tap()
        sleep(1)
        shot("paste-running")
        XCTAssertFalse(XCUIApplication(bundleIdentifier: "com.apple.springboard").alerts.firstMatch.exists, "iOS asked for permission")
        XCTAssert(app.staticTexts["Pasting…"].waitForNonExistence(timeout: 90))
        sleep(1)
        XCUIDevice.shared.orientation = .landscapeLeft
        sleep(2)
        shot("paste-landscape")
        XCUIDevice.shared.orientation = .portrait
    }

    /// Runs against a test VM that plays a moving picture between still text, on port VEIN_PORT.
    func testVideo() throws {
        let app = XCUIApplication(), env = ProcessInfo.processInfo.environment
        app.launchEnvironment["VEIN_KEY"] = try XCTUnwrap(env["VEIN_KEY"])
        app.launchEnvironment["VEIN_PORT"] = env["VEIN_PORT"]
        app.launchEnvironment["VEIN_OPEN"] = "1"
        app.launch()
        XCTAssert(app.descendants(matching: .any)["remote"].waitForExistence(timeout: 5))
        sleep(3)
        for name in ["Bandwidth", "Compression and fps"] {
            let id = name == "Bandwidth" ? "hud.bandwidth" : "hud.picture"
            if app.descendants(matching: .any)[id].exists { continue }
            app.buttons["More"].tap()
            sleep(1)
            shot("v1-menu")
            app.descendants(matching: .any).matching(NSPredicate(format: "label == %@", name)).firstMatch.tap()
            XCTAssert(app.descendants(matching: .any)[id].waitForExistence(timeout: 3))
        }
        sleep(12)
        shot("v2-portrait")
        XCUIDevice.shared.orientation = .landscapeLeft
        sleep(3)
        shot("v3-landscape")
        app.descendants(matching: .any)["remote"].pinch(withScale: 4, velocity: 3)
        sleep(1)
        shot("v4-zoomed")
        let a = XCTAttachment(string: app.descendants(matching: .any)["hud.bandwidth"].label + " | " + app.descendants(matching: .any)["hud.picture"].label)
        a.name = "hud-text"
        a.lifetime = .keepAlways
        add(a)
        XCUIDevice.shared.orientation = .portrait
        sleep(2)
        app.buttons["More"].tap()
        app.buttons["Gestures"].tap()
        sleep(1)
        shot("v5-gestures")
        app.buttons["Done"].tap()
        app.buttons["Omarchy shortcuts"].tap()
        sleep(1)
        let all = app.buttons["All shortcuts…"], menu = app.collectionViews.firstMatch
        for up in [true, true, false, false, false, false] where !all.isHittable { if up { menu.swipeUp() } else { menu.swipeDown() } }
        all.tap()
        sleep(1)
        shot("v6-shortcuts")
        app.buttons["Done"].tap()
        app.buttons["More"].tap()
        app.buttons["Disconnect"].tap()
        app.buttons["Add connection"].tap()
        sleep(1)
        shot("v7-editor")
        app.buttons["Cancel"].tap()
        XCTAssert(app.buttons.matching(NSPredicate(format: "identifier BEGINSWITH 'connection-'")).firstMatch.waitForExistence(timeout: 3))
    }
}
