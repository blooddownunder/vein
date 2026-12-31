"""Run only in upgrade.sh's isolated Sway session with disposable settings."""
import contextlib
import json
import os
from pathlib import Path
import re
import selectors
import signal
import socket
import struct
import subprocess
import time
from urllib.parse import urlsplit

from websockets.sync.client import connect


OLD, NEW = Path("/packages/old"), Path("/packages/new")
KEY = Path(".config/vein/key")
ADDRESS = "127.0.0.1:4900"
VERSION = os.environ["VERSION"]
DRAWN = rb"[1-9]\d* frames/s, [1-9]\d* drawn/s"


@contextlib.contextmanager
def run(*command):
    with subprocess.Popen(command, stderr=subprocess.PIPE, stdout=subprocess.PIPE) as p:
        try:
            yield p
        finally:
            p.kill()


def expect(p, pattern):
    deadline = time.monotonic() + 7
    with selectors.DefaultSelector() as poll:
        poll.register(p.stderr, selectors.EVENT_READ)
        log = b""
        while not re.search(pattern, log):
            if not poll.select(max(0, deadline - time.monotonic())):
                raise AssertionError((pattern, log))
            chunk = os.read(p.stderr.fileno(), 8192)
            assert chunk, (pattern, log)
            log += chunk


@contextlib.contextmanager
def desktop():
    runtime = Path(os.environ["XDG_RUNTIME_DIR"])
    runtime.mkdir(mode=0o700)
    Path("sway.conf").write_text(
        "xwayland disable\noutput * mode 800x600\n"
        "bindsym F8 exec touch /home/ubuntu/typed\n"
        "bindsym --whole-window button1 exec touch /home/ubuntu/clicked\n")
    with run("sway", "-c", str(Path("sway.conf").resolve())) as compositor:
        deadline = time.monotonic() + 8
        while True:
            assert compositor.poll() is None, compositor.stderr.read()
            display = next((p for p in runtime.glob("wayland-*") if p.is_socket()), None)
            ipc = next((p for p in runtime.glob("sway-ipc.*.sock") if p.is_socket()), None)
            if display and ipc:
                break
            assert time.monotonic() < deadline, "No private Wayland display"
            time.sleep(.05)
        os.environ["WAYLAND_DISPLAY"] = display.name
        os.environ["SWAYSOCK"] = str(ipc)
        with run("swaybg", "-c", "#163d85") as bg:
            while True:
                assert bg.poll() is None, bg.stderr.read()
                frame = subprocess.check_output(["grim", "-t", "ppm", "-"])
                if frame.endswith(bytes.fromhex("163d85") * (800 * 600)):
                    break
                assert time.monotonic() < deadline, "Missing test background"
                time.sleep(.05)
            try:
                yield
            except BaseException:
                print("sway status:", compositor.poll())
                compositor.kill()
                print(compositor.stderr.read().decode(errors="replace"))
                raise


@contextlib.contextmanager
def server(package):
    with run(package / "vein-server", "--listen", "127.0.0.1", "--video", "off", "--lossy", "off") as p:
        expect(p, b"listening on UDP 4900")
        try:
            yield
            assert p.poll() is None
        except BaseException:
            p.kill()
            print(package.name, "server:", p.stderr.read().decode(errors="replace"))
            raise


@contextlib.contextmanager
def client(package, *options, key=KEY, size=(800, 600)):
    dump = Path(f"{package.name}.bgra")
    dump.unlink(missing_ok=True)
    with run(package / "vein", "--key", key, "--stats", "--dump", dump, *options, ADDRESS) as p:
        expect(p, DRAWN)
        yield p
        p.send_signal(signal.SIGINT)
        assert p.wait(timeout=4) == 0, p.stderr.read()
    # The pointer is a separate layer on this version of Sway.
    data = dump.read_bytes()
    assert struct.unpack("<II", data[:8]) == size
    pixels = size[0] * size[1]
    assert len(data) == 8 + pixels * 4
    for channel, value in enumerate(bytes.fromhex("853d16")):
        assert data[8 + channel::4] == bytes([value]) * pixels


def sway(*args):
    return json.loads(subprocess.check_output(["swaymsg", "-r", *args]))


def helper(legacy, check_input=False):
    # Re-open the exact same saved entry on both sides of the server upgrade.
    with run(NEW / "vein-viewer", "--no-open") as viewer:
        link = urlsplit(viewer.stdout.readline().decode().strip())
        assert link.hostname == "127.0.0.1" and link.fragment
        with connect("ws://" + link.netloc + "/session", origin="http://" + link.netloc, proxy=None) as ws:
            def send(action, **values):
                ws.send(json.dumps(dict(action=action, **values)))

            def message():
                while True:
                    data = ws.recv(timeout=5)
                    if isinstance(data, str):
                        return json.loads(data)

            ws.send(link.fragment)
            rows = message()["displays"]
            if legacy:
                assert not rows
                send("preview", link=f"vein://{ADDRESS}?name=Desktop&key={KEY.read_text().strip()}")
                entry = message()["preview"]
                send("pair", id=entry["id"])
            else:
                assert len(rows) == 1
                entry = rows[0]
                send("connect", id=entry["id"], address=ADDRESS)
            assert message()["connecting"]["address"] == ADDRESS
            connected = message()
            assert connected == {"state": "connected", "server": "legacy" if legacy else VERSION, "control": True}, connected
            received_tiles = False
            while not received_tiles:
                packet = ws.recv(timeout=5)
                assert isinstance(packet, bytes), packet
                i = 0
                while i < len(packet):
                    size, kind = struct.unpack_from("<HB", packet, i)
                    if kind == 16:  # First batch with actual tiles.
                        received_tiles = True
                        break
                    i += size + 2
            if check_input:
                # The same virtual pointer must still work after reopening
                # screen capture on a seat with no physical input devices.
                send("input", events=[
                    [1, 3, 0, 15000], [1, 3, 1, 16000], [1, 0, 0, 0],
                    [1, 1, 272, 1], [1, 0, 0, 0], [1, 1, 272, 0], [1, 0, 0, 0],
                    [0, 1, 66, 1], [0, 0, 0, 0], [0, 1, 66, 0], [0, 0, 0, 0]])
                deadline = time.monotonic() + 4
                for name in ("typed", "clicked"):
                    while not Path(name).exists():
                        assert time.monotonic() < deadline, f"Missing input: {name}"
                        time.sleep(.02)
                    Path(name).unlink()
            send("disconnect")
            assert message()["state"] == "closed"
            assert message()["displays"][0]["id"] == entry["id"]


def check():
    with server(OLD):
        saved = KEY.read_bytes()
        with client(NEW):
            # Managed-only choices must refuse the old server before opening
            # another session that could displace its only controller.
            for option in ("--view-only", "--take-over"):
                with run(NEW / "vein", "--key", KEY, option, ADDRESS) as cli:
                    assert cli.wait(timeout=6) == 1 and b"update the server" in cli.stderr.read()
    # A second capture on the released server can close a headless Sway 1.11
    # session. Use a fresh old process here; keep the same desktop and key.
    with server(OLD):
        assert KEY.read_bytes() == saved
        helper(True)
        print(f"0.1.1 server → {VERSION} SDL and browser helper: shared key, pixels and unsupported choices passed.")
    with server(NEW):
        assert KEY.read_bytes() == saved
        helper(False)
        helper(False, check_input=True)
        token, device = Path("phone.invite"), Path("phone.key")
        token.write_bytes(subprocess.check_output([NEW / "vein-server", "invite", "Phone"]))
        size = (640, 480)
        with client(OLD, size=size) as controller:
            with run(NEW / "vein", "--pair", token, "--key", device, ADDRESS) as cli:
                assert cli.wait(timeout=6) == 1 and b"already in use" in cli.stderr.read()
            token.unlink()
            with client(NEW, "--view-only", key=device, size=size) as observer:
                # Replace the output while both clients are connected. An
                # old pointer mapping must not survive the change of screen.
                assert sway("create_output")[0]["success"]
                assert sway("output", "HEADLESS-2", "mode", "640x480")[0]["success"]
                assert sway("output", "HEADLESS-1", "unplug")[0]["success"]
                expect(observer, DRAWN)
                expect(controller, DRAWN)
                assert sum(d["type"] == "pointer" for d in sway("-t", "get_inputs")) == 1
        helper(False, check_input=True)
        with client(NEW, key=device, size=size):
            subprocess.run([NEW / "vein-server", "revoke", "legacy"], check=True)
        print(f"{VERSION} server → 0.1.1 SDL and saved helper: reconnect, keyboard, pointer, busy, watching, display replacement and exact pixels passed.")
    with server(NEW):
        with client(NEW, key=device, size=size):
            with run(OLD / "vein", "--key", KEY, ADDRESS) as cli:
                assert cli.wait(timeout=9) == 1 and b"no answer" in cli.stderr.read()
        print("After restart, the original shared key stayed revoked and managed access still worked.")


if __name__ == "__main__":
    assert socket.gethostname() == "vein-upgrade" and socket.if_nameindex() == [(1, "lo")] and os.geteuid()
    os.umask(0o077)
    with desktop():
        check()
