"""A private session bus stand-in for the GNOME/KDE permission dialog.

Run via test_access, which isolates both the session bus and runtime paths.
The PipeWire peer is deliberately silent: no local display or sound is read.
"""
import contextlib
import ctypes
import os
from pathlib import Path
import signal
import socket
import subprocess
import time

import dbus
from dbus.mainloop.glib import DBusGMainLoop
from dbus.service import BusName, Object, method
from gi.repository import GLib


DESKTOP = "org.freedesktop.portal.Desktop"
ROOT = "/org/freedesktop/portal/desktop"
REMOTE = "org.freedesktop.portal.RemoteDesktop"
CAST = "org.freedesktop.portal.ScreenCast"
CONFIG = Path(os.environ["XDG_CONFIG_HOME"]) / "vein"


class InputServer:
    """The compositor's end of the portal's private emulated-input socket."""
    def __init__(self, cleanup):
        lib = self.lib = ctypes.CDLL("libeis.so.1")
        pointer = ctypes.c_void_p
        for name, result in {
            "eis_new": pointer, "eis_unref": pointer, "eis_setup_backend_fd": ctypes.c_int,
            "eis_backend_fd_add_client": ctypes.c_int, "eis_dispatch": None,
            "eis_get_event": pointer, "eis_event_get_type": ctypes.c_int, "eis_event_unref": pointer,
            "eis_event_get_client": pointer, "eis_client_connect": None,
            "eis_client_is_sender": ctypes.c_bool, "eis_client_get_name": ctypes.c_char_p,
        }.items():
            func = getattr(lib, name)
            func.argtypes, func.restype = [pointer], result
        self.ctx = lib.eis_new(None)
        assert self.ctx
        cleanup.callback(lib.eis_unref, self.ctx)
        assert lib.eis_setup_backend_fd(self.ctx) == 0
        self.connected = False

    def socket(self):
        fd = self.lib.eis_backend_fd_add_client(self.ctx)
        assert fd >= 0
        try:
            return dbus.types.UnixFd(fd)
        finally:
            os.close(fd)

    def active(self):
        lib = self.lib
        lib.eis_dispatch(self.ctx)
        while event := lib.eis_get_event(self.ctx):
            try:
                kind = lib.eis_event_get_type(event)
                if kind == 1:  # EIS_EVENT_CLIENT_CONNECT
                    client = lib.eis_event_get_client(event)
                    assert lib.eis_client_is_sender(client) and lib.eis_client_get_name(client) == b"Vein"
                    lib.eis_client_connect(client)
                    self.connected = True
                elif kind == 2:  # EIS_EVENT_CLIENT_DISCONNECT
                    self.connected = False
            finally:
                lib.eis_event_unref(event)
        return self.connected


class ScreenSaver(Object):
    locked = False

    @method("org.gnome.ScreenSaver", out_signature="b")
    def GetActive(self):
        return self.locked


class Portal(Object):
    def __init__(self, bus, cleanup):
        super().__init__(BusName(DESKTOP, bus), ROOT)
        self.bus, self.cleanup = bus, cleanup
        self.pending = None
        self.input = None
        self.reject_stream = False
        self.opened = 0

    @method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        return dbus.UInt32({(REMOTE, "AvailableDeviceTypes"): 3, (CAST, "AvailableCursorModes"): 4}[interface, name])

    def emit(self, path, kind, name, *args):
        signal = dbus.lowlevel.SignalMessage(path, "org.freedesktop.portal." + kind, name)
        signal.append(*args, signature="ua{sv}" if kind == "Request" else "a{sv}")
        self.bus.send_message(signal)

    def respond(self, options, values=None):
        path = ROOT + "/request/" + options["handle_token"]
        if values is None:
            self.pending = path
        else:
            GLib.idle_add(self.emit, path, "Request", "Response", 0, values)
        return path

    @method(REMOTE, in_signature="a{sv}", out_signature="o")
    def CreateSession(self, options):
        self.session = ROOT + "/session/" + options["session_handle_token"]
        return self.respond(options, {"session_handle": self.session})

    @method(REMOTE, in_signature="oa{sv}", out_signature="o")
    def SelectDevices(self, session, options):
        self.restoring = "restore_token" in options
        return self.respond(options, {})

    @method(CAST, in_signature="oa{sv}", out_signature="o")
    def SelectSources(self, session, options):
        return self.respond(options, {})

    @method(REMOTE, in_signature="osa{sv}", out_signature="o")
    def Start(self, session, parent, options):
        return self.respond(options)

    @method(REMOTE, in_signature="oa{sv}", out_signature="h")
    def ConnectToEIS(self, session, options):
        if not self.input:
            raise dbus.DBusException("Legacy portal", name="org.freedesktop.DBus.Error.UnknownMethod")
        assert session == self.session
        return self.input.socket()

    @method(CAST, in_signature="oa{sv}", out_signature="h")
    def OpenPipeWireRemote(self, session, options):
        self.opened += 1
        if self.reject_stream:
            raise dbus.DBusException("No display", name="org.freedesktop.portal.Error.Failed")
        rx, tx = socket.socketpair()
        self.peer = self.cleanup.enter_context(tx)
        tx.setblocking(False)
        with rx:
            return dbus.types.UnixFd(rx.fileno())

    def pipewire_started(self):
        # The portal can successfully hand out an FD while the PipeWire
        # thread is stuck. Require traffic from the actual capture loop.
        try:
            return bool(self.peer.recv(65536))
        except BlockingIOError:
            return False

    def pipewire_stopped(self):
        try:
            return not self.peer.recv(65536)
        except BlockingIOError:
            return False
        except ConnectionResetError:
            return True

    def answer(self, devices):
        assert self.pending
        result = {} if devices is None else {
            "streams": dbus.Array([(1, {})], signature="(ua{sv})"),
            "devices": dbus.UInt32(devices),
            "restore_token": "fixture",
        }
        self.emit(self.pending, "Request", "Response", int(devices is None), result)
        self.pending = None

    def stop(self):
        self.emit(self.session, "Session", "Closed", {})


def wait_for(test, reason, timeout=5):
    loop = GLib.MainContext.default()
    deadline = time.monotonic() + timeout
    while not test():
        if time.monotonic() > deadline:
            raise AssertionError(reason)
        if not loop.iteration(False):
            time.sleep(.005)


@contextlib.contextmanager
def program(*args):
    with subprocess.Popen(args, stderr=subprocess.PIPE) as p:
        try:
            os.set_blocking(p.stderr.fileno(), False)
            yield p
        except BaseException:
            print((p.stderr.read() or b"").decode(errors="replace"))
            raise
        finally:
            p.kill()


def check():
    DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    saver = ScreenSaver(BusName("org.gnome.ScreenSaver", bus), "/org/gnome/ScreenSaver")
    with contextlib.ExitStack() as resources:
        portal = Portal(bus, resources)
        for scenario in ("deny", "close-prompt", "stop", "lock", "missing-stream", "reconnect"):
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
                s.bind(("127.0.0.1", 0))
                port = str(s.getsockname()[1])
            with program("build/vein-server", "--listen", "127.0.0.1", "--port", port, "--video", "off") as server:
                def state(value):
                    def matches():
                        assert server.poll() is None, "server stopped"
                        status = CONFIG / "pairing/status"
                        if not status.exists():
                            return False
                        parts = status.read_text().split()
                        return parts[0] == str(server.pid) and parts[2:] == [port, "portal", value, "127.0.0.1", "off"]
                    wait_for(matches, f"{scenario}: missing state {value}")

                wait_for(lambda: portal.pending or server.poll() is not None, "no desktop prompt")
                state("waiting-permission")
                command = ["build/vein", "--key", CONFIG / "key", "127.0.0.1:" + port]
                with program(*command) as controller:
                    # Send real HELLOs while the local prompt is pending.
                    time.sleep(.35)
                    assert controller.poll() is None and not controller.stderr.read()
                    if scenario in ("deny", "close-prompt"):
                        if scenario == "deny":
                            portal.answer(None)
                        else:
                            portal.stop()
                            portal.pending = None
                        state("permission-denied")
                        assert not controller.stderr.read()
                        continue
                    opened = portal.opened
                    portal.reject_stream = scenario == "missing-stream"
                    if scenario == "reconnect" and os.getenv("VEIN_TEST_EIS") == "1":
                        # Without libei, the old GNOME pointer API cannot reach
                        # the lower-right corner on a scaled display.
                        portal.input = InputServer(resources)
                    portal.answer(0 if scenario == "lock" else 3)
                    wait_for(lambda: portal.opened > opened, "no request for the display")
                    if portal.reject_stream:
                        state("portal-unavailable")
                    else:
                        state("limited-input" if scenario == "lock" else "ready")
                        wait_for(lambda: b"connected" in (controller.stderr.read() or b""), "controller did not connect")
                        if scenario == "reconnect":
                            if portal.input:
                                wait_for(portal.input.active, "no emulated input connection")
                            wait_for(portal.pipewire_started, "initial capture never started")
                            controller.send_signal(signal.SIGINT)
                            wait_for(lambda: controller.poll() is not None, "client did not quit")
                            wait_for(portal.pipewire_stopped, "old capture still open")
                            with program(*command, "--view-only") as again:
                                wait_for(lambda: portal.opened == opened + 2, "no second capture request")
                                wait_for(portal.pipewire_started, "capture loop stuck after disconnect")
                                if portal.input:
                                    assert portal.input.active()
                                portal.stop()
                                state("stopped")
                                wait_for(lambda: again.poll() is not None, "viewer still connected")
                                wait_for(portal.pipewire_stopped, "second capture still open")
                                if portal.input:
                                    wait_for(lambda: not portal.input.active(), "input connection survived Stop")
                            continue
                        for args in (["invite", "Phone"], ["key"]):
                            result = subprocess.run(["build/vein-server", *args], capture_output=True)
                            assert result.returncode and not result.stdout and b"Disconnect all viewers" in result.stderr
                        assert b"Phone" not in subprocess.check_output(["build/vein-server", "devices"])
                        with program(*command, "--view-only") as viewer:
                            wait_for(lambda: b"view only" in (viewer.stderr.read() or b""), "viewer did not connect")
                            saver.locked = scenario == "lock"
                            portal.stop()
                            state("stopped")
                            wait_for(lambda: viewer.poll() is not None, "viewer still connected")
                            assert b"sharing stopped" in viewer.stderr.read()
                    wait_for(lambda: controller.poll() is not None, "controller still connected")
                    assert b"sharing stopped" in controller.stderr.read()
                    if scenario == "lock":
                        state("locked")
                        saver.locked = False
                        wait_for(lambda: portal.pending, "unlock did not restore the portal")
                        assert portal.restoring
                        portal.answer(3)
                        state("ready")
                        with program(*command) as again:
                            wait_for(lambda: b"connected" in (again.stderr.read() or b""), "reconnect failed after unlock")
                            portal.stop()
                            state("stopped")
                    if not portal.reject_stream:
                        wait_for(lambda: not (CONFIG / "desktop-token").exists(), "Stop retained the restore token")
                        assert not portal.pending, "Stop re-opened the permission prompt"
                        assert len(subprocess.check_output(["build/vein-server", "key"]).strip()) == 64


if __name__ == "__main__":
    assert os.getenv("VEIN_PRIVATE_BUS_TEST") == "1"
    check()
