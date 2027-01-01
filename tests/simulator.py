"""Exercise the iPhone UI against a disposable loopback display on the Mac."""
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile


def run_viewer(display, command, env, *, timeout=300):
    def invitation(process):
        token = process.stdout.readline().strip()
        if not re.fullmatch("[0-9a-f]{64}", token):
            raise RuntimeError("Loopback display could not create an invitation")
        if env.get("GITHUB_ACTIONS") == "true":
            # XCTest logs the URL passed to XCUIApplication.open().
            print(f"::add-mask::{token}", flush=True)
        return token

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        port = s.getsockname()[1]
    with tempfile.TemporaryDirectory() as directory:
        with subprocess.Popen([display, str(port), directory, "--viewer"], text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
            try:
                if server.stdout.readline() != "ready\n":
                    raise RuntimeError("Loopback display did not start")
                viewer = invitation(server)
                # Issue both invitations before capture starts. A Mac client
                # controls the display while the iPhone joins and reconnects.
                client = Path(display).with_name("test-access")
                with subprocess.Popen([client, str(port), directory, "laptop"], text=True,
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE) as laptop:
                    try:
                        phone = invitation(laptop)
                        url = f"vein://127.0.0.1:{port}?name=Simulator%20display&invite="
                        subprocess.run(command, check=True, timeout=timeout, env={
                            **env, "TEST_RUNNER_VEIN_VIEWER_LINK": f"{url}{viewer}&role=view",
                            "TEST_RUNNER_VEIN_CONTROL_LINK": f"{url}{phone}&role=control"})
                        # A busy simulator can stall the host for tens of seconds.
                        # The client still requires MOVED and a fresh viewer frame.
                        laptop.communicate(timeout=60)
                        if laptop.returncode:
                            raise RuntimeError("The other controller did not receive the handover or reconnect")
                    finally:
                        laptop.kill()
                output = server.communicate(timeout=5)[0]
                if server.returncode or "capture started" not in output or "key " in output or "clipboard " in output:
                    raise RuntimeError("Unexpected viewer session or input")
            finally:
                server.kill()
        db = (Path(directory) / "devices.db").read_text()
        rows = db.splitlines()
        confirmed = set()
        for label, row in zip(("V Simulator", "C Laptop", "C Phone"), rows[1:]):
            match = re.fullmatch(r"[0-9a-f]{16} 0 [1-9]\d* ([VC]) ([0-9a-f]{64})\t(.+)", row)
            if not match or f"{match[1]} {match[3]}" != label:
                raise RuntimeError(f"Missing confirmed access for {label}")
            confirmed.add(match[2])
        if (len(rows) != 4 or rows[0] != "vein-devices 1 managed" or len(confirmed) != 3
                or viewer in db or phone in db):
            raise RuntimeError("Expected independent viewer, laptop and phone pairings")


def iphone(inventory):
    # A fresh CI image can have an installed runtime without any bootable
    # devices yet. Use a model supported by the runtime in that case.
    runtimes = [r for r in inventory["runtimes"] if r["isAvailable"] and ".iOS-26-" in r["identifier"]]
    for runtime in sorted(runtimes, key=lambda r: tuple(map(int, r["version"].split("."))), reverse=True):
        identifier = runtime["identifier"]
        models = [d.get("deviceTypeIdentifier", "") for d in inventory["devices"].get(identifier, [])
                  if d["isAvailable"]]
        models.extend(d["identifier"] for d in runtime.get("supportedDeviceTypes", []))
        phones = [model for model in models if ".iPhone-" in model]
        if phones:
            # Prefer a 2x display to reduce the simulator's rendering load.
            compact = "com.apple.CoreSimulator.SimDeviceType.iPhone-SE-3rd-generation"
            return (compact if compact in phones else phones[0]), identifier
    raise RuntimeError("Install an iOS 26 simulator runtime with iPhone support in Xcode")


def simulator(display, xcodebuild):
    simctl = ["xcrun", "simctl"]
    model = iphone(json.loads(subprocess.check_output([*simctl, "list", "-j"])))
    print("Testing on", *model, flush=True)
    # Never erase or change an existing simulator's Keychain or saved rows.
    device = subprocess.check_output([*simctl, "create", "Vein pairing test", *model], text=True).strip()
    if not re.fullmatch(r"[0-9A-Fa-f]{8}(?:-[0-9A-Fa-f]{4}){3}-[0-9A-Fa-f]{12}", device):
        raise RuntimeError("Could not identify the test simulator")
    try:
        build = [*xcodebuild, "-destination", f"platform=iOS Simulator,id={device}", "-configuration", "Debug"]
        subprocess.run([*build, "build-for-testing"], check=True)
        # First boot on a hosted Mac can spend several minutes migrating iOS
        # data. Retry a stalled boot once, before issuing any invitations.
        boot = [*simctl, "bootstatus", device, "-b"]
        try:
            subprocess.run(boot, check=True, timeout=600)
        except subprocess.TimeoutExpired:
            print("Simulator startup timed out. Restarting the test iPhone once.", file=sys.stderr)
            subprocess.run([*simctl, "shutdown", device], check=False, timeout=60)
            subprocess.run(boot, check=True, timeout=600)
        # Warming XCTest and checking the invitation sheet can take several
        # minutes. Start the real five-minute invitations only after that.
        test = [*build, "-parallel-testing-enabled", "NO"]
        subprocess.run([*test, "-only-testing:VeinUITests/SessionTests/testManagedInvitation",
                        "test-without-building"], check=True, timeout=600)
        run_viewer(display, [*test, "-only-testing:VeinUITests/SessionTests/testSavedViewer",
                             "test-without-building"], os.environ, timeout=720)
    finally:
        subprocess.run([*simctl, "shutdown", device], check=False)
        subprocess.run([*simctl, "delete", device], check=True)


if __name__ == "__main__":
    simulator(sys.argv[1], sys.argv[2:])
