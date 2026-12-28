#!/usr/bin/env python3
"""A small TURN relay (RFC 5766) for the tests, on this machine only: python3 turn_server.py PORT USER PASSWORD

Written from the RFC with Python's own hashlib, apart from the client it tests (RSDK/Net/Turn.hpp). It checks every signature,
makes the nonce stale now and then, and does not check who a permission is for (all are 127.0.0.1 here)."""
import hashlib
import hmac
import os
import selectors
import socket
import struct
import sys

COOKIE = b"\x21\x12\xa4\x42"
port, user, password = int(sys.argv[1]), sys.argv[2].encode(), sys.argv[3].encode()
REALM = b"test realm"
KEY = hashlib.md5(user + b":" + REALM + b":" + password).digest()


def attr(kind, value):
    return struct.pack(">HH", kind, len(value)) + value + b"\0" * (-len(value) % 4)


def coded(address):
    ip = struct.unpack(">I", socket.inet_aton(address[0]))[0] ^ 0x2112A442
    return struct.pack(">BBHI", 0, 1, address[1] ^ 0x2112, ip)


def decoded(value):
    _, _, p, ip = struct.unpack(">BBHI", value)
    return socket.inet_ntoa(struct.pack(">I", ip ^ 0x2112A442)), p ^ 0x2112


main = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
main.bind(("127.0.0.1", port))
select = selectors.DefaultSelector()
select.register(main, selectors.EVENT_READ, None)
clients = {}  # address -> its socket on the outside
nonce, used = os.urandom(8).hex().encode(), 0


def handle(data, client):
    global nonce, used
    kind, length = struct.unpack(">HH", data[:4])
    assert data[4:8] == COOKIE and len(data) == 20 + length and length % 4 == 0, "bad head"
    found, at = {}, 20
    while at < len(data):
        k, n = struct.unpack(">HH", data[at : at + 4])
        found.setdefault(k, (data[at + 4 : at + 4 + n], at))
        at += 4 + (n + 3) // 4 * 4

    def reply(kind, *attributes):
        body = b"".join(attributes)
        main.sendto(struct.pack(">HH", kind, len(body)) + data[4:20] + body, client)

    if kind == 0x0016:
        if client in clients:
            clients[client].sendto(found[0x13][0], decoded(found[0x12][0]))
        return
    challenge = attr(0x14, REALM), attr(0x15, nonce)
    if 8 not in found:
        return reply(kind | 0x110, attr(9, b"\0\0\x04\x01no"), *challenge)
    signature, at = found[8]
    head = struct.pack(">HH", kind, at - 20 + 24) + data[4:20]
    good = hmac.new(KEY, head + data[20:at], hashlib.sha1).digest()
    assert hmac.compare_digest(good, signature), "wrong signature"
    assert found[6][0] == user and found[0x14][0] == REALM
    used += 1
    if found[0x15][0] != nonce or used == 2:
        nonce = os.urandom(8).hex().encode()
        return reply(kind | 0x110, attr(9, b"\0\0\x04\x26stale"), attr(0x14, REALM), attr(0x15, nonce))
    if kind == 3:
        if client not in clients:
            out = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            out.bind(("127.0.0.1", 0))
            clients[client] = out
            select.register(out, selectors.EVENT_READ, client)
        return reply(0x103, attr(0x16, coded(clients[client].getsockname())), attr(0x20, coded(client)), attr(0x0D, struct.pack(">I", 600)))
    if kind == 4 and struct.unpack(">I", found[0x0D][0])[0] == 0 and client in clients:
        out = clients.pop(client)
        select.unregister(out)
        out.close()
    reply(kind | 0x100)


while True:
    for key, _ in select.select():
        if key.fileobj.fileno() < 0:  # released by the packet just before
            continue
        data, address = key.fileobj.recvfrom(2048)
        if key.data is None:
            handle(data, address)
        else:
            body = attr(0x12, coded(address)) + attr(0x13, data)
            main.sendto(struct.pack(">HH", 0x17, len(body)) + COOKIE + os.urandom(12) + body, key.data)
