"""Invoked by discovery.sh in a network namespace with no route to the host."""
import asyncio
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
from urllib.parse import urlsplit


async def check():
    import websockets
    import vein_support

    family, version = os.environ["FAMILY"], os.environ["VERSION"]
    assert vein_support.address() == ("fd00::3" if family == "ipv6" else "192.0.2.2")
    viewer = subprocess.Popen(["/fixture/usr/bin/vein-viewer", "--no-open"], stdout=subprocess.PIPE, text=True)
    publishers = []
    try:
        launch = urlsplit(viewer.stdout.readline().strip())
        assert launch.hostname == "127.0.0.1" and launch.fragment
        async with websockets.connect("ws://" + launch.netloc + "/session", origin="http://" + launch.netloc) as ws:
            await ws.send(launch.fragment)
            assert json.loads(await ws.recv()) == {"displays": [], "version": version}
            expected = {}

            def publish(label, port, address=None):
                command = ["/fixture/usr/lib/vein/veind", "--publish-only", "--discoverable", label, "--port", str(port)]
                if address:
                    command.extend(["--listen", address])
                publishers.append(subprocess.Popen(command))
                expected[label] = (address, port)

            # Force a split mDNS reply. A legacy unicast answer from Avahi
            # truncates at 512 bytes without necessarily setting the TC bit.
            publish("Lab PC", 4900)
            publish("Vein-103", 4901, "192.0.2.42")
            publish("Vein-104", 4902, "fd00::3")
            for i in range(12):
                publish(f"VM {i}", 5000 + i, "192.0.2.42")
            browse = subprocess.Popen(["stdbuf", "-oL", "avahi-browse", "-pr", "_vein._udp"],
                                      stdout=subprocess.PIPE, text=True)
            try:
                names = set()
                for line in browse.stdout:
                    if line.startswith("="):
                        names.add(line.split(";")[3])
                    if len(names) == len(expected):
                        break
                assert len(names) == len(expected), names
            finally:
                browse.terminate()
                browse.wait()
            for _ in range(2):
                await ws.send('{"action":"nearby"}')
                rows = json.loads(await asyncio.wait_for(ws.recv(), 5))["nearby"]
                assert len(rows) == len(expected) and {r["name"] for r in rows} == expected.keys(), rows
                for row in rows:
                    assert row["version"] == version, row
                    host, port = expected[row["name"]]
                    if host:
                        target = f"[{host}]" if ":" in host else host
                        assert row["address"] == f"{target}:{port}" and not row.get("aliases"), row
                    else:
                        hosts = {"192.0.2.2:4900", "192.0.2.42:4900"} if family != "ipv6" else set()
                        if family != "ipv4":
                            hosts.add("[fd00::3]:4900")
                        assert {row["address"], *row.get("aliases", [])} == hosts, row
                print(f"{family}: found all {len(rows)} displays with the packaged viewer", flush=True)
    finally:
        for process in [viewer, *publishers]:
            process.terminate()
            process.wait()


if __name__ == "__main__":
    if socket.gethostname() != "vein-fixture" or {name for _, name in socket.if_nameindex()} != {"lo", "vein0", "sink"}:
        sys.exit("Run inside tests/discovery.sh only")
    sys.path.insert(0, str(Path(__file__).parent / "usr/lib/vein"))
    asyncio.run(check())
