"""Console helpers shared by the Linux desktop and VM packages."""
import argparse
import ipaddress
import json
import os
from pathlib import Path
import re
import socket
import stat
import subprocess
import urllib.parse
import urllib.request


def address(listen=None):
    """Choose a pairing address without requiring Internet access or DNS."""
    bound = bound_address(listen)
    if bound:
        return bound
    v4_only = listen == "0.0.0.0"
    for family, to in ((socket.AF_INET, "192.0.2.1"), (socket.AF_INET6, "2001:db8::1")):
        if v4_only and family == socket.AF_INET6:
            continue
        try:
            with socket.socket(family, socket.SOCK_DGRAM) as s:
                s.connect((to, 9))  # route lookup only
                return s.getsockname()[0]
        except OSError:
            pass
    # A private LAN with no gateway can still have usable addresses. A
    # bare hostname is rarely resolvable by a phone on such a network.
    try:
        links = json.loads(subprocess.check_output(["ip", "-j", "address", "show", "up"],
                                                   stderr=subprocess.DEVNULL, timeout=2))
        choices = []
        for link in links:
            if "LOOPBACK" in link.get("flags", []):
                continue
            lan = link["ifname"].startswith(("en", "eth", "wl", "bond", "vmbr", "br0"))
            for entry in link.get("addr_info", []):
                if entry.get("scope") != "global" or any(entry.get(k) for k in ("tentative", "dadfailed", "deprecated")):
                    continue
                try:
                    ip = ip_address(entry["local"])
                except (KeyError, ValueError):
                    continue
                if ip.is_loopback or ip.is_unspecified or ip.is_link_local or (v4_only and ip.version != 4):
                    continue
                choices.append(((not lan, bool(entry.get("temporary")), ip.version), str(ip)))
        if choices:
            return min(choices, key=lambda choice: choice[0])[1]
    except (OSError, ValueError, KeyError, subprocess.SubprocessError):
        pass
    return socket.gethostname()


def ip_address(text):
    if "%" in text:
        raise ValueError("scoped addresses are local to each device")
    ip = ipaddress.ip_address(text)
    if ip.version == 6 and ip.is_link_local:
        raise ValueError("IPv6 link-local addresses need an interface scope")
    v4 = ip if ip.version == 4 else ip.ipv4_mapped
    if ip.is_multicast or (v4 and not 0 < v4.packed[0] < 224 and not ip.is_unspecified):
        raise ValueError("use a unicast address")
    return ip


def listen_address(text):
    try:
        return str(ip_address(text))
    except ValueError:
        raise argparse.ArgumentTypeError("use a local IPv4 or IPv6 address") from None


def host_name(text):
    try:
        ip = ip_address(text)
    except ValueError:
        if len(text) > 253 or not text.strip(".0123456789") or not all(
                re.fullmatch(r"[a-zA-Z0-9](?:[a-zA-Z0-9-]{0,61}[a-zA-Z0-9])?", part)
                for part in text.removesuffix(".").split(".")):
            raise argparse.ArgumentTypeError("use the server's IP address or host name") from None
        return text.removesuffix(".")
    if ip.is_unspecified:
        raise argparse.ArgumentTypeError("use an address other devices can reach")
    return str(ip)


def bound_address(listen):
    """Advertise a specific binding in preference to the default route."""
    if not listen or listen == "*":
        return None
    ip = ip_address(listen)
    return None if ip.is_unspecified else str(ip)


def label(text):
    if not text.strip() or len(text.encode("utf-8")) > 63 or not text.isprintable():
        raise argparse.ArgumentTypeError("use a short device name (1–63 bytes)")
    return text.strip()


def pair_options(p):
    p.add_argument("--device", type=label, default="New device", help="person or device to recognise later, e.g. 'Jo phone'")
    p.add_argument("--view-only", action="store_true", help="allow viewing without input or clipboard")
    p.add_argument("--address", type=host_name, help="server address to put in the invitation")
    p.add_argument("--link", action="store_true", help="print the private link instead of a QR code")


def invite(server, args, name, port, o, listen=None):
    try:
        host = host_name(o.address or address(listen))
    except (argparse.ArgumentTypeError, ValueError):
        raise ValueError("cannot determine a reachable address. Supply --address HOST") from None
    if not 0 < int(port) <= 65535:
        raise ValueError("check the configured UDP port")
    name = "".join(c for c in name if c.isprintable()).strip()[:63] or "Vein"
    role = "view" if o.view_only else "control"
    cmd = [server, *args, *(["--view-only"] if o.view_only else []), "--", "invite", o.device]
    # Never put the invitation secret in argv, a log, or an error message.
    token = subprocess.check_output(cmd, text=True).strip()
    if not re.fullmatch("[0-9a-f]{64}", token):
        raise ValueError("server returned an invalid invitation")
    query = urllib.parse.urlencode(dict(name=name, invite=token, role=role), quote_via=urllib.parse.quote)
    link = f"vein://{'[' + host + ']' if ':' in host else host}:{port}?{query}"
    if o.link:
        print(link)
        return
    subprocess.run([server, "--qr"], input=link, check=True, text=True)
    print(f"{name} · {host} · UDP {port} · {role} · {o.device}")
    print("Scan with Camera and connect within 5 minutes. This code works once. Keep it private.")
    print("Issue a separate invitation for each device. Use --link to pair a laptop.")


def active(service, directory, user=False):
    """Ignore stale status after logout and distinguish an older running server."""
    cmd = ["systemctl", *(["--user"] if user else []), "show", service, "-p", "MainPID", "--value"]
    pid = subprocess.run(cmd, capture_output=True, text=True).stdout.strip()
    if not pid.isdigit() or pid == "0":
        return None
    # The VM manager runs as root. Only read a small regular file inside the
    # service's own state directory, including when the service is stopping.
    flags = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK
    try:
        base = os.open(directory, flags | os.O_DIRECTORY)
        try:
            fd = os.open("status", flags, dir_fd=base)
            try:
                st = os.fstat(fd)
                if not stat.S_ISREG(st.st_mode) or st.st_size > 512 or st.st_uid != os.fstat(base).st_uid:
                    return dict(pid=pid)
                text = os.read(fd, 513).decode("ascii").split()
            finally:
                os.close(fd)
        finally:
            os.close(base)
        if (len(text) in (5, 7) and text[0] == pid and text[2].isdigit() and 0 < int(text[2]) <= 65535
                and all(s.isprintable() for s in text)):
            info = dict(pid=pid, version=text[1], port=int(text[2]), mode=text[3], state=text[4])
            if len(text) == 7:
                publisher = text[6]
                if publisher == "systemd" and not user and service.startswith("vein@"):
                    unit = "vein-discovery@" + service.removeprefix("vein@")
                    up = subprocess.run(["systemctl", "is-active", "-q", unit]).returncode == 0
                    publisher = "running" if up else "unavailable"
                if publisher not in ("off", "running", "unavailable"):
                    return dict(pid=pid)
                info.update(listen="*" if text[5] == "*" else str(ip_address(text[5])), publisher=publisher)
            return info
    except (OSError, ValueError):
        pass
    return dict(pid=pid)


def update(version, hint):
    url = "https://api.github.com/repos/blooddownunder/vein/releases/latest"
    with urllib.request.urlopen(url, timeout=8) as r:
        tag = json.loads(r.read(1024 * 1024))["tag_name"]
    def parts(v):
        if not re.fullmatch(r"\d+\.\d+\.\d+", v):
            raise ValueError("unrecognised release version")
        return tuple(map(int, v.split(".")))
    latest = tag.removeprefix("v")
    if parts(latest) > parts(version):
        print(f"Vein {latest} is available. Installed: {version}. {hint}")
        print(f"https://github.com/blooddownunder/vein/releases/tag/v{latest}")
    else:
        print(f"Vein {version} is current. Latest public version: {latest}.")
