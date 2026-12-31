"""Offline VM setup, upgrade diagnostics and update checks. Never call a host manager."""
import argparse
import contextlib
import io
import itertools
import json
import os
from pathlib import Path
import runpy
import tempfile
import unittest
import urllib.parse
from unittest.mock import patch


commands = runpy.run_path(str(Path(__file__).resolve().parents[1] / "servers/qemu/package/vein"))
support = commands["support"]


class ProxmoxTest(unittest.TestCase):
    def setUp(self):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        self.settings = {"memory": "current=2048", "args": "-cpu host -name 'My VM'", "vga": "virtio", "bios": "ovmf"}
        self.previous = self.settings.copy()
        self.fail = False
        host = commands["Proxmox"]()
        self.host = host
        host.resolve = lambda vm: "104"
        host.vms = lambda: {"104": ("Lab PC", False)}
        self.env = commands["main"].__globals__
        stack.enter_context(patch.dict(self.env, ETC=str(root / "etc"), PRIVATE=str(root / "private"),
                                      STATE=str(root / "state"), RUN=str(root / "run"), host=lambda: host,
                                      run=self.fake, address=lambda listen: "192.0.2.1", VERSION="0.2.0"))
        self.active = stack.enter_context(patch.object(support, "active", return_value=None))
        self.procs = stack.enter_context(patch("subprocess.run"))
        self.procs.return_value.returncode = 0
        self.issue = stack.enter_context(patch("subprocess.check_output", return_value="ac" * 32))

    def fake(self, *args):
        if args[0] == "systemctl":
            self.assertEqual(args[1:], ("enable", "--now", "vein@104.socket"))
            return ""
        if args[0] == "pvesh":
            self.assertEqual(args[2], "/nodes/localhost/qemu/104/pending")
            return json.dumps([{"key": k, "pending": v} for k, v in self.settings.items()])
        if args == ("/usr/bin/kvm", "-device", "help"):
            return '\n'.join(f'name "{n}-pci"' for n in ("vhost-user-gpu", "vhost-user-input", "vhost-user-snd"))
        self.assertEqual(args[:3], ("qm", "set", "104"))
        if self.fail:
            raise commands["Stop"]("simulated qm failure")
        for k, v in zip(args[3::2], args[4::2]):
            if k == "--delete":
                for key in v.split(","):
                    del self.settings[key]
            else:
                self.settings[k[2:]] = v
        return ""

    def invoke(self, command, *args):
        out, err = io.StringIO(), io.StringIO()
        # main() checks for root. Directory ownership checks use the actual test user.
        ids = itertools.chain([0], itertools.repeat(os.geteuid()))
        with patch("sys.argv", ["vein", command, "104", *args]), patch("os.geteuid", side_effect=ids), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            code = commands["main"]()
        return code, out.getvalue(), err.getvalue()

    def test_setup_pair_detach(self):
        code, text, err = self.invoke("setup", "--port", "5201", "--discoverable", "--view-only", "--device", "Jo phone",
                                      "--address", "fd00::a", "--link")
        self.assertFalse(code)
        self.assertIn("Start the VM", err)
        self.assertEqual(len(text.splitlines()), 1)
        u = urllib.parse.urlsplit(text.strip())
        self.assertEqual((u.scheme, u.hostname, u.port), ("vein", "fd00::a", 5201))
        self.assertEqual(urllib.parse.parse_qs(u.query), {"name": ["Lab PC"], "role": ["view"], "invite": ["ac"*32]})
        self.assertEqual(self.issue.call_args.args[0][-4:], ["--view-only", "--", "invite", "Jo phone"])
        self.assertEqual(self.settings["vga"], "none")
        self.assertIn("size=2048M", self.settings["args"])
        self.assertTrue(self.settings["args"].startswith(self.previous["args"] + " "))
        self.assertIn("--discoverable", commands["conf_read"]("104")["OPTIONS"])
        key = Path(commands["key_path"]("104"))
        original = key.read_bytes()
        self.invoke("setup", "--no-pair", "--sound", "hda")
        self.assertEqual(key.read_bytes(), original)
        self.assertEqual(self.settings["args"].count("id=vein-gpu,"), 1)
        self.assertIn("id=vein-wave,", self.settings["args"])
        self.issue.assert_called_once()
        self.invoke("detach")
        self.assertEqual(self.settings, self.previous)
        self.assertFalse(key.exists())
        self.assertFalse(Path(commands["pair_path"]("104")).exists())

    def test_failed_setup_rolls_back(self):
        self.fail = True
        with self.assertRaisesRegex(SystemExit, "simulated"):
            self.invoke("setup", "--port", "5200")
        self.assertIsNone(commands["conf_read"]("104"))
        self.assertFalse(Path(commands["state_path"]("104")).exists())
        self.fail = False
        self.invoke("setup", "--no-pair", "--port", "5200")
        before = self.settings.copy()
        self.fail = True
        with self.assertRaisesRegex(SystemExit, "simulated"):
            self.invoke("setup", "--port", "5201")
        self.assertEqual(commands["conf_read"]("104")["PORT"], "5200")
        self.assertEqual(self.settings, before)
        self.issue.assert_not_called()

    def test_pair_uses_running_address(self):
        _, link, _ = self.invoke("setup", "--options=--video off --listen=192.0.2.10", "--link", "--discoverable")
        self.assertIn("vein://192.0.2.10:", link)
        self.active.return_value = {"pid": "123", "version": "0.2.0", "port": 5101, "listen": "192.0.2.10",
                                    "mode": "1920x1080@120", "publisher": "unavailable"}
        _, link, _ = self.invoke("setup", "--listen", "fd00::a", "--no-discovery", "--port", "5101", "--link")
        self.assertIn("vein://192.0.2.10:5101?", link)
        self.assertEqual(commands["conf_read"]("104")["OPTIONS"], "--video off --listen fd00::a")
        _, report, _ = self.invoke("doctor", "--json")
        self.assertIn("Discovery failed", report)
        self.active.return_value = None
        _, link, _ = self.invoke("pair", "--link")
        self.assertIn("vein://[fd00::a]:5101?", link)
        _, link, _ = self.invoke("pair", "--link", "--address", "lab.local.")
        self.assertIn("vein://lab.local:5101?", link)

    def test_live_upgrade_does_not_restart_display(self):
        self.active.return_value = {"pid": "123"}
        code, out, err = self.invoke("setup", "--port", "5201", "--link")
        self.assertEqual(code, 1)
        self.assertIn("full start", err)
        self.assertFalse(out)
        with self.assertRaisesRegex(SystemExit, "older display"):
            self.invoke("pair")
        self.issue.assert_not_called()
        self.active.return_value = {"pid": "123", "version": "0.2.0", "port": 5200}
        _, link, _ = self.invoke("pair", "--address", "lab.local", "--link")
        self.assertIn("lab.local:5200?", link)
        self.procs.assert_not_called()

    def test_running_settings_and_discovery(self):
        self.invoke("setup", "--no-pair", "--port", "5201", "--listen", "192.0.2.10", "--discoverable")
        self.host.vms = lambda: {"104": ("Lab PC", True)}
        info = {"pid": "100", "version": "0.2.0", "port": 5201, "listen": "192.0.2.10",
                "mode": "1920x1080@120", "publisher": "running"}
        self.active.return_value = info
        for state in ("running", "unavailable", "off"):
            with self.subTest(publisher=state):
                info["publisher"] = state
                code, text, _ = self.invoke("doctor", "--json")
                self.assertEqual(code, 0)
                report = json.loads(text)
                self.assertEqual(report["active"], info)
                self.assertEqual("Changes pending" in text, state == "off")
                self.assertEqual("Discovery failed" in text, state == "unavailable")
        info["publisher"] = "running"
        _, link, _ = self.invoke("setup", "--listen", "fd00::2", "--port", "6000", "--no-discovery", "--link")
        self.assertTrue(link.startswith("vein://192.0.2.10:5201?"))
        _, text, _ = self.invoke("doctor", "--json")
        self.assertIn("Changes pending", text)
        self.assertEqual(json.loads(text)["listen"], "fd00::2")
        self.assertNotIn("invite=", text)
        self.active.return_value = {**info, "listen": "fd00::2", "port": 6000, "publisher": "off"}
        self.assertNotIn("Changes pending", self.invoke("doctor", "--json")[1])
        self.assertTrue(self.invoke("pair", "--link")[1].startswith("vein://[fd00::2]:6000?"))


class HelperTest(unittest.TestCase):
    def test_pairing_without_a_default_route(self):
        def addr(ip, scope="global", **options):
            return dict(local=ip, scope=scope, **options)
        interfaces = [
            dict(ifname="lo", flags=["LOOPBACK"], addr_info=[addr("127.0.0.1")]),
            dict(ifname="docker0", addr_info=[addr("172.17.0.1"), addr("224.0.0.1"), dict(scope="global")]),
            dict(ifname="enp1s0", addr_info=[addr("fe80::1", scope="link"), addr("fd00::1", tentative=True),
                                            addr("fd00::2", temporary=True), addr("fd00::3")]),
        ]
        with patch("socket.socket", side_effect=OSError), patch("subprocess.check_output") as addresses:
            self.assertEqual(support.address("fd00::10"), "fd00::10")
            addresses.assert_not_called()
            addresses.return_value = json.dumps(interfaces)
            self.assertEqual(support.address(), "fd00::3")
            self.assertEqual(support.address("0.0.0.0"), "172.17.0.1")
            interfaces.append(dict(ifname="vmbr0", addr_info=[addr("192.168.10.1")]))
            addresses.return_value = json.dumps(interfaces)
            self.assertEqual(support.address("*"), "192.168.10.1")
            addresses.side_effect = FileNotFoundError
            with patch("socket.gethostname", return_value="desk"):
                self.assertEqual(support.address(), "desk")

    def test_update(self):
        for tag, expected in (("v0.10.1", "is available"), ("v0.1.1", "is current"), ("0.2.0", "is current")):
            out = io.StringIO()
            with patch("urllib.request.urlopen", return_value=io.BytesIO(json.dumps({"tag_name": tag}).encode())), \
                    contextlib.redirect_stdout(out):
                support.update("0.2.0", "Restart only when ready.")
            self.assertIn(expected, out.getvalue())
        with patch("urllib.request.urlopen", return_value=io.BytesIO(b'{"tag_name":"v2.0.0/else"}')):
            with self.assertRaises(ValueError):
                support.update("0.2.0", "")

    def test_address_and_diagnostics(self):
        for text in ("app@host", "host/path", "fe80::1", "fe80::1%eth0", "host:22", "foo\nbar", "", "0.0.0.0",
                     "999.1.2.3", "224.0.0.1", "255.255.255.255", "0.1.2.3", "123", "1.2.3.4.",
                     "::", "ff02::1", "::ffff:239.1.2.3", "::ffff:0.0.0.0"):
            with self.assertRaises(argparse.ArgumentTypeError):
                support.host_name(text)
        for text in ("0.0.0.0", "::"):
            self.assertIsNone(support.bound_address(support.listen_address(text)))
        with tempfile.TemporaryDirectory() as d, patch("subprocess.run") as proc:
            proc.return_value.stdout = "83\n"
            path = Path(d) / "status"
            path.write_text("82 0.2.0 4901 portal ready\n")
            self.assertEqual(support.active("display", d), {"pid": "83"})
            path.write_text("83 0.2.0 4901 portal limited-input\n")
            self.assertEqual(support.active("display", d)["state"], "limited-input")
            path.write_text("83 0.2.0 4901 portal ready 192.0.2.2 running\n")
            info = support.active("display", d)
            self.assertEqual((info["publisher"], info["listen"]), ("running", "192.0.2.2"))
            path.write_text("83 0.2.0 4901 portal ready * off\n")
            self.assertEqual(support.active("display", d)["listen"], "*")
            path.write_text("83 0.2.0 4901 1920x1080@120 ready * systemd\n")
            self.assertEqual(support.active("display", d, user=True), {"pid": "83"})
            for code, state in ((0, "running"), (3, "unavailable")):
                proc.return_value.returncode = code
                self.assertEqual(support.active("vein@104.service", d)["publisher"], state)
                proc.assert_called_with(["systemctl", "is-active", "-q", "vein-discovery@104.service"])
            path.write_text("83 0.2.0 4901 portal ready not-an-ip running\n")
            self.assertEqual(support.active("display", d), {"pid": "83"})
            for bad in ("ready * broken", "ready 127.0.0.1", "ready ff02::1 running", "ready * off extra"):
                path.write_text(f"83 0.2.0 4901 portal {bad}\n")
                self.assertEqual(support.active("display", d), {"pid": "83"})
            path.rename(path.with_suffix(".old"))
            path.symlink_to(path.with_suffix(".old"))
            self.assertEqual(support.active("display", d), {"pid": "83"})
