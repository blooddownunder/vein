#!/usr/bin/env python3
"""Sends garbage and near-valid datagrams to a running veind. usage: fuzz.py PORT COUNT"""
import os, random, socket, struct, sys

port, count = int(sys.argv[1]), int(sys.argv[2])
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.connect(("127.0.0.1", port))
r = random.Random(1)
for i in range(count):
    kind = r.choice([1, 1, 2, 16, 32, 33, 34, 35, r.randrange(256)])
    n = r.choice([0, 1, 2, 15, 16, 31, 32, 33, 68, 69, 100, 600, 1400, 9000])
    body = os.urandom(n)
    pkt = struct.pack("<BB", kind, r.choice([1, 1, 1, 0, 255])) + body
    try:
        s.send(pkt[: r.choice([len(pkt), 68, 1, 17])])
    except OSError:
        pass
s.settimeout(0.3)
try:
    s.recv(100)
    sys.exit("veind answered an unauthenticated packet")
except (TimeoutError, OSError):
    print("fuzz: no answer to", count, "bad packets")
