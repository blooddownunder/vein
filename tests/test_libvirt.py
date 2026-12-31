"""Exercise the package's XML changes without touching a running hypervisor."""
import runpy
import tempfile
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path
from unittest.mock import patch


commands = runpy.run_path(str(Path(__file__).resolve().parents[1] / "servers/qemu/package/vein"))
Libvirt = commands["Libvirt"]


class ConsoleTest(unittest.TestCase):
    def test_custom_qemu_options(self):
        qemu = "{" + commands["QEMU_NS"] + "}"
        before = ["-drive", "file=/data/vein-backup.img,if=none", "-nodefaults", "-name", "vein-test"]
        after = ["-chardev", "socket,id=other,path=/run/vein/test/custom.sock",
                 "-device", '{"driver":"virtio-serial-pci","id":"vein-other"}']

        def append(words):
            for word in words:
                ET.SubElement(line, qemu + "arg", value=word)

        for hda in (True, False):
            with self.subTest(hda=hda):
                root = ET.Element("domain")
                line = ET.SubElement(root, qemu + "commandline")
                append(before)
                env = ET.SubElement(line, qemu + "env", name="OWNER", value="vein-test")
                original = ET.tostring(root)
                self.assertFalse(Libvirt.strip(root))
                self.assertEqual(ET.tostring(root), original)
                append(commands["device_args"]("test", hda))
                append(after)
                self.assertTrue(Libvirt.strip(root))
                self.assertEqual([a.get("value") for a in line.findall(qemu + "arg")], before + after)
                self.assertIs(line.find(qemu + "env"), env)
                self.assertFalse(Libvirt.strip(root))

    def check_console(self, graphics, backend, extra):
        xml = f"""<domain>
          <vcpu>2</vcpu><os firmware="efi"><type arch="x86_64">hvm</type></os>
          <devices>
            <channel type="unix"><target name="org.qemu.guest_agent.0"/></channel>
            <graphics type="{graphics}" port="5901"><listen type="address" address="127.0.0.1"/></graphics>
            <sound model="ich9"/><audio id="1" type="{backend}"/>
            <video><model type="virtio" heads="1"/></video>
            {extra}
          </devices>
        </domain>"""
        root = ET.fromstring(xml)
        host = Libvirt()
        host.xml = lambda vm: root
        host.define = lambda domain: None
        args = ["-chardev", "socket,id=vein-gpu,path=/run/vein/test/gpu.sock"]
        with tempfile.TemporaryDirectory() as state, patch.dict(
            Libvirt.attach.__globals__, STATE=state, devices=lambda *a: args
        ):
            for fresh in (True, False):
                host.attach("test", fresh)
                dev = root.find("devices")
                self.assertIsNone(dev.find("graphics"))
                self.assertIsNone(dev.find("sound"))
                self.assertIsNone(dev.find("./*[@type='spicevmc']"))
                self.assertEqual(dev.find("video/model").get("type"), "none")
                self.assertEqual(dev.find("channel/target").get("name"), "org.qemu.guest_agent.0")
                self.assertEqual([a.get("type") for a in dev.findall("audio")], ["none"])
            host.detach("test")
        self.assertIsNone(root.find("memoryBacking"))
        self.assertIsNone(root.find("{*}commandline"))

        def devices(domain):
            return sorted(ET.canonicalize(ET.tostring(d), strip_text=True) for d in domain.find("devices"))

        self.assertEqual(devices(root), devices(ET.fromstring(xml)))

    def test_spice(self):
        self.check_console("spice", "spice", """
          <channel type="spicevmc"><target name="com.redhat.spice.0"/></channel>
          <redirdev bus="usb" type="spicevmc"/>
          <redirdev bus="usb" type="spicevmc"/>""")

    def test_vnc(self):
        self.check_console("vnc", "none", "")

    def test_sound_without_spice_or_vnc(self):
        for graphics in ("", '<graphics type="egl-headless"/>'):
            with self.subTest(graphics=graphics):
                dev = ET.fromstring(f"""<devices>
                  {graphics}
                  <sound model="ich9"/><audio id="1" type="none"/>
                </devices>""")
                before = ET.tostring(dev)
                self.assertEqual(Libvirt.take_console(dev), [])
                self.assertEqual(ET.tostring(dev), before)

    def test_separate_audio_backend(self):
        dev = ET.fromstring("""<devices>
          <graphics type="spice"/>
          <sound model="ich9"><audio id="2"/></sound>
          <audio id="1" type="spice"/><audio id="2" type="pipewire"/>
        </devices>""")
        saved = Libvirt.take_console(dev)
        self.assertEqual(dev.find("sound/audio").get("id"), "2")
        self.assertIsNotNone(dev.find("audio[@type='pipewire']"))
        Libvirt.put_console(dev, saved)
        self.assertEqual(len(dev.findall("audio")), 2)
