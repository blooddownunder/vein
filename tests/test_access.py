"""Real UDP sessions against an isolated display. No desktop or VM required."""
from pathlib import Path
import argparse
import concurrent.futures
import contextlib
import io
import os
import selectors
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.parse

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import vein_support


def port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return str(s.getsockname()[1])


def read_qr(output, directory):
    """Render the two half-blocks of each terminal cell and scan the result."""
    rows = []
    for line in output.splitlines():
        if not line.startswith("\033[38;5;16;48;5;231m"):
            continue
        cells = line.split("m", 1)[1].removesuffix("\033[0m")
        for black in ("█▀", "█▄"):
            row = b"".join((b"\0" if cell in black else b"\xff") * 6 for cell in cells)
            rows.extend([row] * 6)
    if not rows or any(len(row) != len(rows[0]) for row in rows):
        raise ValueError("Expected a rectangular terminal QR code")
    with tempfile.NamedTemporaryFile(dir=directory, suffix=".pgm") as image:
        image.write(f"P5\n{len(rows[0])} {len(rows)}\n255\n".encode() + b"".join(rows))
        image.flush()
        return subprocess.check_output(["ZXingReader", "-formats", "QRCode", "-bytes", image.name], text=True)


@contextlib.contextmanager
def dropped_packets(target, blank=False, lost_goodbye=False):
    """Relay each client separately; drop screen data or just the disconnects."""
    with contextlib.ExitStack() as resources:
        poll = resources.enter_context(selectors.DefaultSelector())
        front = resources.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
        front.bind(("127.0.0.1", 0))
        front.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2**21)
        poll.register(front, selectors.EVENT_READ)
        done = threading.Event()
        routes, dropped, modes = {}, set(), {}

        def forward():
            while not done.is_set():
                for event, _ in poll.select(.05):
                    s = event.fileobj
                    packet, origin = s.recvfrom(9216)
                    if s is front:
                        if lost_goodbye and packet[0] == 35:  # BYE
                            dropped.add((origin, 35))
                            continue
                        if origin not in routes:
                            back = resources.enter_context(socket.socket(socket.AF_INET, socket.SOCK_DGRAM))
                            back.connect(("127.0.0.1", int(target)))
                            back.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2**21)
                            routes[origin] = back
                            poll.register(back, selectors.EVENT_READ, origin)
                        routes[origin].send(packet)
                    elif lost_goodbye:
                        front.sendto(packet, event.data)
                    else:
                        kind = packet[0]
                        unique = (event.data, kind)
                        if blank:
                            if kind == 16:
                                dropped.add(unique)
                            else:
                                front.sendto(packet, event.data)
                            continue
                        if kind == 18 and event.data != next(iter(routes)):
                            # Delay each mode change to the watchers, but
                            # allow the controller to display it immediately.
                            now = time.monotonic()
                            start, previous = modes.get(event.data, (now, now))
                            if now - previous > .12:
                                start = now
                            modes[event.data] = start, now
                            if now - start < .08:
                                dropped.add(unique)
                                continue
                        if kind == 17 or (kind in (19, 20, 27) and unique not in dropped):
                            dropped.add(unique)
                            continue
                        if kind == 16 and int.from_bytes(packet[8:16], "little") % 53 == 1:
                            dropped.add(unique)
                            continue
                        front.sendto(packet, event.data)

        with concurrent.futures.ThreadPoolExecutor(1) as pool:
            task = pool.submit(forward)
            try:
                yield str(front.getsockname()[1]), dropped
            finally:
                done.set()
                task.result(timeout=3)


@unittest.skipUnless(Path("build/test-display").exists(), "run ./build.sh access first")
class TestAccess(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name)
        self.ctl = ["build/veind", "--devices", self.path]

    def test_device_file(self):
        def issue(i):
            return subprocess.check_output([*self.ctl, "invite", f"Phone {i}"], text=True).strip()
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            tokens = list(pool.map(issue, range(32)))
        self.assertEqual(len(set(tokens)), 32)
        db = self.path / "devices.db"
        self.assertEqual(db.stat().st_mode & 0o777, 0o600)
        self.assertNotEqual(subprocess.call([*self.ctl, "invite", "Full"], stderr=subprocess.PIPE), 0)
        text = subprocess.check_output([*self.ctl, "devices"], text=True)
        self.assertEqual(text.count("pending"), 32)
        self.assertFalse(any(t in text for t in tokens))
        lines = db.read_text().splitlines()
        fields = lines[1].split(" ", 2)
        lines[1] = f"{fields[0]} {int(time.time()) - 1} {fields[2]}"
        db.write_text("\n".join(lines) + "\n")
        issue(33)
        self.assertNotIn(fields[0], db.read_text())
        for bad in ("", "   ", "a\nb", "a" * 64):
            self.assertNotEqual(subprocess.call([*self.ctl, "invite", bad], stderr=subprocess.PIPE), 0)
        db.chmod(0o644)
        self.assertNotEqual(subprocess.call([*self.ctl, "devices"]), 0)
        db.chmod(0o600)
        db.write_text("truncated")
        self.assertNotEqual(subprocess.call([*self.ctl, "devices"]), 0)

    @unittest.skipUnless(sys.platform.startswith("linux"), "requires Linux /proc")
    def test_retired_device_directory(self):
        # systemd can keep a reference to the old StateDirectory after a
        # live VM detach. It must not become an empty, legacy-enabled store.
        directory = self.path / "retired"
        directory.mkdir(mode=0o700)
        fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
        self.addCleanup(os.close, fd)
        cmd = ["build/veind", "--devices", f"/proc/self/fd/{fd}/.", "devices"]
        self.assertIn(b"legacy", subprocess.check_output(cmd, pass_fds=(fd,)))
        directory.rmdir()
        result = subprocess.run(cmd, pass_fds=(fd,), capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(result.stdout)

    @contextlib.contextmanager
    def display(self, address=None):
        address = address or port()
        key = self.path / "test-credential"
        if not key.exists():
            subprocess.run(["build/veind", "--genkey", key], check=True)
        with subprocess.Popen(["build/test-display", address, self.path, key], text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as server:
            try:
                self.assertEqual(server.stdout.readline(), "ready\n")
                yield address, server
            finally:
                server.kill()

    def check_sessions(self, loss):
        with self.display() as (address, server):
            path = dropped_packets(address) if loss else contextlib.nullcontext((address, set()))
            with path as (entry, dropped):
                subprocess.run(["build/test-access", entry, self.path], stdout=server.stdin, check=True, timeout=40)
            if loss:
                for expected in (16, 17, 18, 19, 20, 27):
                    self.assertGreaterEqual(sum(kind == expected for _, kind in dropped), 3)
            output = server.communicate(timeout=3)[0]
            self.assertIn("key 31 1\nreleased", output)
            self.assertIn("key 34 1\nreleased", output)
            self.assertNotIn("key 32", output)
            self.assertNotIn("key 33", output)
            self.assertNotIn("clipboard", output)
            self.assertEqual(output.count("capture started"), 1)
            self.assertEqual(output.count("capture stopped"), 1)
            self.assertEqual(server.returncode, 0)

    def test_pair_watch_handover_and_revoke(self):
        self.check_sessions(False)

    def test_repair_for_multiple_viewers(self):
        self.check_sessions(True)

    def test_mode_and_cursor_are_not_a_picture(self):
        with self.display() as (address, _), dropped_packets(address, blank=True) as (entry, dropped):
            subprocess.run(["build/test-access", entry, self.path, "blank"], check=True, timeout=8)
            self.assertTrue(any(kind == 16 for _, kind in dropped))

    def test_dual_stack_pair_and_reconnect(self):
        with self.display() as (address, _):
            subprocess.run(["build/test-access", address, self.path, "dual"], check=True, timeout=15)

    def test_cancel_during_address_fallback(self):
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as v4, \
                socket.socket(socket.AF_INET6, socket.SOCK_DGRAM) as v6, selectors.DefaultSelector() as poll:
            v4.bind(("127.0.0.1", 0))
            address = v4.getsockname()[1]
            v6.bind(("::1", address))
            for s in (v4, v6):
                poll.register(s, selectors.EVENT_READ)
            with subprocess.Popen(["build/test-access", str(address), self.path, "cancel"], stdin=subprocess.PIPE) as cli:
                try:
                    ready = poll.select(3)
                    self.assertEqual(len(ready), 1)
                    self.assertEqual(len(ready[0][0].fileobj.recv(1024)), 68)
                    cli.communicate(b"x", timeout=3)
                    self.assertEqual(cli.returncode, 0)
                    self.assertFalse(poll.select(0), "continued trying credentials or addresses after cancellation")
                finally:
                    cli.kill()

    def test_video_after_resize_and_packet_loss(self):
        subprocess.run(["build/test-video"], check=True, timeout=5)

    def test_held_input_during_ack_stall(self):
        subprocess.run(["build/test-input"], check=True, timeout=5)

    def test_sound_on_join(self):
        subprocess.run(["build/test-sound"], check=True, timeout=5)

    @unittest.skipUnless(Path("build/vein-setup").exists() and shutil.which("ZXingReader") and os.geteuid(),
                         "requires the desktop build, zxing-cpp-tools and an unprivileged user")
    def test_desktop_qr(self):
        # Only systemd's PID is simulated. Exercise the real setup command,
        # device file, active listener selection and terminal rendering.
        systemctl = self.path / "systemctl"
        systemctl.write_text("#!/bin/sh\necho 1234\n")
        systemctl.chmod(0o700)
        env = {**os.environ, "XDG_CONFIG_HOME": str(self.path), "PATH": f"{self.path}:{os.environ['PATH']}"}
        store = self.path / "vein/pairing"
        store.mkdir(mode=0o700, parents=True)
        (store / "status").write_text("1234 0.2.0 5123 portal ready fd00::1 off\n")
        output = subprocess.check_output(["build/vein-setup", "pair", "--device", "Guest", "--view-only"],
                                         env=env, text=True)
        self.assertNotIn("invite=", output)
        url = urllib.parse.urlsplit(read_qr(output, self.path))
        self.assertEqual((url.scheme, url.hostname, url.port), ("vein", "fd00::1", 5123))
        params = urllib.parse.parse_qs(url.query, strict_parsing=True)
        self.assertEqual(params["role"], ["view"])
        self.assertEqual(params["name"], [socket.gethostname()])
        self.assertRegex(params["invite"][0], r"^[0-9a-f]{64}$")
        self.assertIn(" V " + params["invite"][0] + "\tGuest\n", (store / "devices.db").read_text())

    @unittest.skipUnless(Path("build/swift/test-session").exists(), "run tests/apple-session.sh first")
    def test_simulator_display(self):
        import simulator
        env = {**os.environ, "HOME": str(self.path), "XDG_CONFIG_HOME": str(self.path)}
        simulator.run_viewer("build/test-display", ["build/swift/test-session", "--viewer"], env)

    def check_swift_resume(self, viewing):
        env = {**os.environ, "HOME": str(self.path), "XDG_CONFIG_HOME": str(self.path)}
        with self.display() as (target, server):
            with dropped_packets(target, lost_goodbye=True) as (address, dropped):
                lines = [Path("VERSION").read_text().strip()]
                for name in (["Phone", "Guest 1", "Guest 2", "Waiting"] if viewing else ["Phone"]):
                    opts = argparse.Namespace(device=name, view_only=viewing, address=None, link=True)
                    with contextlib.redirect_stdout(io.StringIO()) as output:
                        vein_support.invite(self.ctl[0], self.ctl[1:], "Lab + café; A&B", address, opts, "127.0.0.1")
                    lines.append(output.getvalue().strip())
                mode = "--resume-viewer" if viewing else "--resume"
                subprocess.run(["build/swift/test-session", address, mode], env=env, text=True,
                               input="\n".join(lines) + "\n", check=True, timeout=20)
                self.assertTrue(dropped)
            # The old session expired naturally; a takeover would have
            # kept capture running. With other viewers, it must stay live.
            output = server.communicate(timeout=3)[0]
            self.assertEqual(output.count("capture started"), 1 if viewing else 2)
            self.assertNotIn("key ", output)

    @unittest.skipUnless(Path("build/swift/test-session").exists(), "run tests/apple-session.sh first")
    def test_swift_resume_after_lost_goodbye(self):
        self.check_swift_resume(False)

    @unittest.skipUnless(Path("build/swift/test-session").exists(), "run tests/apple-session.sh first")
    def test_swift_resume_with_all_viewers(self):
        self.check_swift_resume(True)

    @unittest.skipUnless(Path("build/swift/test-session").exists(), "run tests/apple-session.sh first")
    def test_swift_sessions(self):
        address = port()
        env = {**os.environ, "HOME": str(self.path), "XDG_CONFIG_HOME": str(self.path)}
        with subprocess.Popen(["build/swift/test-session", address], env=env, text=True,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE) as client:
            try:
                with self.display(address) as (_, server):
                    client.stdin.write(Path("VERSION").read_text().strip() + "\n")
                    for name in ("Phone", "Laptop", "Guest"):
                        opts = argparse.Namespace(device=name, view_only=name == "Guest", address=None, link=True)
                        with contextlib.redirect_stdout(io.StringIO()) as output:
                            vein_support.invite(self.ctl[0], self.ctl[1:], "Lab + café; A&B", address, opts, "127.0.0.1")
                        link = output.getvalue().strip()
                        if name != "Laptop" and shutil.which("ZXingReader"):
                            code = subprocess.check_output([self.ctl[0], "--qr"], input=link, text=True)
                            link = read_qr(code, self.path)
                        client.stdin.write(link + "\n")
                    client.stdin.flush()
                    with selectors.DefaultSelector() as poll:
                        poll.register(client.stdout, selectors.EVENT_READ)
                        self.assertTrue(poll.select(20))
                        self.assertEqual(client.stdout.readline(), "restart\n")
                    events = [s for s in server.communicate(timeout=3)[0].splitlines() if s.startswith("key ")]
                    self.assertEqual(events[:4], ["key 30 1", "key 30 0", "key 42 1", "key 30 1"])
                    self.assertCountEqual(events[4:], ["key 30 0", "key 42 0"])
                with self.display(address) as (_, server):
                    client.communicate("ready\n", timeout=20)
                    self.assertEqual(client.returncode, 0)
                    self.assertIn("key 35 1\nkey 35 0\n", server.communicate(timeout=3)[0])
                    self.assertNotIn("pending", subprocess.check_output([*self.ctl, "devices"], text=True))
            finally:
                client.kill()

    def test_display_restore_and_stop(self):
        with self.display() as (address, server):
            subprocess.run(["build/test-access", address, self.path, "suspend"], stdin=server.stdout,
                           stdout=server.stdin, check=True, timeout=20)
            output = server.communicate(timeout=3)[0]
            self.assertNotIn("key 40", output)
            self.assertIn("key 41 1\nreleased", output)
            self.assertEqual(output.count("capture started"), 1)
            self.assertEqual(output.count("capture stopped"), 1)
            self.assertEqual(server.returncode, 0)

    @unittest.skipUnless(Path("build/vein-server").exists() and Path("build/vein").exists()
                         and shutil.which("dbus-run-session"), "requires the Linux desktop build and D-Bus")
    def test_portal_permission_lifecycle(self):
        env = {**os.environ, "VEIN_PRIVATE_BUS_TEST": "1", "HOME": str(self.path),
               "XDG_RUNTIME_DIR": str(self.path), "XDG_CONFIG_HOME": str(self.path),
               "WAYLAND_DISPLAY": "absent", "PIPEWIRE_REMOTE": "absent", "SDL_VIDEODRIVER": "dummy"}
        subprocess.run(["dbus-run-session", "--", "/usr/bin/python3", "tests/portal.py"],
                       env=env, check=True, timeout=35)

    @unittest.skipUnless(Path("build/vein").exists(), "run ./build.sh cli first")
    def test_cli_waits_for_pixels(self):
        with self.display() as (port, _), dropped_packets(port, blank=True) as (entry, dropped):
            dump = self.path / "blank.bgra"
            with subprocess.Popen(["build/vein", "--key", self.path / "test-credential", "--dump", dump,
                                   f"127.0.0.1:{entry}"], stderr=subprocess.PIPE,
                                  env={**os.environ, "SDL_VIDEODRIVER": "dummy"}) as cli:
                try:
                    with selectors.DefaultSelector() as poll:
                        poll.register(cli.stderr, selectors.EVENT_READ)
                        text = b""
                        while b"waiting for display pixels" not in text:
                            self.assertTrue(poll.select(6), text)
                            data = os.read(cli.stderr.fileno(), 4096)
                            self.assertTrue(data, text)
                            text += data
                    self.assertTrue(any(kind == 16 for _, kind in dropped))
                    cli.send_signal(signal.SIGINT)
                    self.assertIn(b"no picture to save", cli.communicate(timeout=3)[1])
                    self.assertEqual(cli.returncode, 1)
                    self.assertFalse(dump.exists())
                finally:
                    cli.kill()

    @unittest.skipUnless(Path("build/vein").exists(), "run ./build.sh cli first")
    def test_resume_cli_pairing(self):
        key, token = self.path / "device", self.path / "code"
        token.write_bytes(subprocess.check_output([*self.ctl, "invite", "Laptop"]))
        token.chmod(0o600)
        cmd = ["build/vein", "--key", key]
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as offline:
            offline.bind(("127.0.0.1", 0))
            with subprocess.Popen([*cmd, "--pair", token, f"127.0.0.1:{offline.getsockname()[1]}"]) as cli:
                try:
                    offline.settimeout(4)
                    offline.recv(1024)
                finally:
                    cli.kill()
        pending = key.read_bytes()
        self.assertEqual(key.stat().st_mode & 0o777, 0o600)
        self.assertTrue(pending.endswith(b"pending " + token.read_bytes()))
        self.assertNotEqual(pending[:64], token.read_bytes()[:64])
        token.unlink()
        with self.display() as (address, server):
            for interrupted in (True, True, False):
                if interrupted:
                    # Once before the server consumes the invitation, once after.
                    key.write_bytes(pending)
                with subprocess.Popen([*cmd, "--view-only", f"localhost:{address}"], stderr=subprocess.PIPE,
                                      env={**os.environ, "SDL_VIDEODRIVER": "dummy"}) as cli:
                    try:
                        with selectors.DefaultSelector() as poll:
                            poll.register(cli.stderr, selectors.EVENT_READ)
                            text = b""
                            while b"view only" not in text:
                                self.assertTrue(poll.select(6), text)
                                data = os.read(cli.stderr.fileno(), 4096)
                                self.assertTrue(data, text)
                                text += data
                        cli.send_signal(signal.SIGINT)
                        self.assertEqual(cli.wait(4), 0)
                    finally:
                        cli.kill()
                self.assertEqual(key.read_bytes(), pending[:65])
            self.assertNotIn("pending", subprocess.check_output([*self.ctl, "devices"], text=True))


if __name__ == "__main__":
    unittest.main()
