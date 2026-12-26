#!/usr/bin/env python3
"""python3 tools/server/test_server.py"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from server import HEAD, JOIN, JOINED, KNOCK_SIZE, MAGIC, PER_SECOND, SILENT, Relay


def join(room):
    return HEAD.pack(MAGIC, JOIN, room).ljust(KNOCK_SIZE, b"\0")


r = Relay(rooms=2)
a, b, c, d = [("10.0.0.%d" % i, 5000) for i in range(4)]
data, to = r.packet(join(7), a, 0)
assert to == a and HEAD.unpack_from(data) == (MAGIC, JOINED, 7) and len(data) == KNOCK_SIZE
assert r.packet(b"hello", a, 0) is None  # alone
assert r.packet(b"hello", b, 0) is None  # not in
r.packet(join(7), b, 1)
assert r.packet(b"hello", a, 1) == (b"hello", b)
assert r.packet(b"there", b, 1) == (b"there", a)
assert r.packet(join(7), c, 1) is None and r.packet(b"x", c, 1) is None  # a third one
r.packet(join(8), c, 1)
assert r.packet(join(9), d, 1) is None  # no more rooms
assert r.packet(b"x", c, 1) is None  # never across rooms
assert r.packet(b"x" * 600, a, 1) is None
assert sum(r.packet(b"x", a, 2) is not None for _ in range(PER_SECOND + 50)) == PER_SECOND
r.packet(b"x", a, 2 + SILENT)
r.forget(3 + SILENT)
assert b not in r.peers and c not in r.peers and list(r.rooms) == [7]
r.packet(join(9), a, 4 + SILENT)  # a new room for a known console
assert list(r.rooms) == [9]
print("server: PASSED")
