// Run with `swift apple/tools/idle.swift` after building mac-debug and server-debug.
// Simulate focus so switching to a different app can't mask a runaway animation.
import Foundation

func cpuSeconds(_ pid: pid_t) throws -> Double {
    let ps = Process(), pipe = Pipe()
    ps.executableURL = URL(fileURLWithPath: "/bin/ps")
    ps.arguments = ["-p", String(pid), "-o", "time="]
    ps.standardOutput = pipe
    try ps.run()
    ps.waitUntilExit()
    let time = String(decoding: pipe.fileHandleForReading.readDataToEndOfFile(), as: UTF8.self)
    let parts = time.trimmingCharacters(in: .whitespacesAndNewlines).split(separator: ":").compactMap { Double($0) }
    guard ps.terminationStatus == 0, parts.count >= 2 else { throw Failure("Cannot read CPU time for \(pid)") }
    return parts.reduce(0) { $0 * 60 + $1 }
}

struct Failure: Error {
    let message: String
    init(_ message: String) { self.message = message }
}

func check(_ name: String) throws {
    let app = Process()
    let apple = URL(fileURLWithPath: #filePath).deletingLastPathComponent().deletingLastPathComponent()
    app.executableURL = apple.appendingPathComponent("build/Build/Products/Debug/\(name).app/Contents/MacOS/\(name)")
    app.arguments = ["-share", "NO", "-ApplePersistenceIgnoreState", "YES"]
    // No automatic connection, user keys or sharing during the test.
    app.environment = ProcessInfo.processInfo.environment.filter { !$0.key.hasPrefix("VEIN_") }
    app.environment?["VEIN_KEY"] = String(repeating: "07", count: 32)
    app.environment?["VEIN_PORT"] = "4900"
    app.environment?["VEIN_TEST_ACTIVE"] = "1"
    try app.run()
    defer { if app.isRunning { app.terminate(); app.waitUntilExit() } }
    let pid = app.processIdentifier, clock = ProcessInfo.processInfo
    func measure(_ seconds: Double) throws -> Double {
        let start = clock.systemUptime, before = try cpuSeconds(pid)
        Thread.sleep(forTimeInterval: seconds)
        let cpu = try cpuSeconds(pid) - before
        return 100 * cpu / (clock.systemUptime - start)
    }
    Thread.sleep(forTimeInterval: 1)
    let intro = try measure(2)
    Thread.sleep(forTimeInterval: 2)
    let percent = try measure(6)
    print(name, String(format: "opening CPU: %.2f%%, idle: %.2f%% of one core", intro, percent))
    guard intro > 2 else { throw Failure("\(name) did not animate; check visibility and Reduce Motion") }
    if percent > 2 { throw Failure("\(name) exceeded 2% while disconnected") }
}

var failed = false
for name in ["Vein", "Vein Server"] {
    do { try check(name) }
    catch { print(error); failed = true }
}
exit(failed ? 1 : 0)
