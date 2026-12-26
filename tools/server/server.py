#!/usr/bin/env python3
"""The dedicated server for Sonic Mania 3DS netplay: both consoles talk to it, so no router is in the way.

    python3 server.py [--port 35018] [--rooms 200]

Run it on a machine both consoles can reach (a small server, or a PC with this UDP port forwarded to it), and write its
address on both consoles: ONLINE > PLAY ONLINE > DEDICATED SERVER ("example.org" or "1.2.3.4:35018"; it is kept in
"netplay-server.txt" in "sdmc:/3ds/Sonic Mania 3DS/"). Windows: start-server.bat.

It hands the packets of the two consoles of a room to each other and reads nothing of them but their first eight bytes. A
room is a number made from the players' code; it takes the first two addresses that ask for it and forgets the silent ones.
Python 3.7 or later, nothing to install.
"""
import argparse
import socket
import struct
import time

HEAD = struct.Struct("<HBxI")  # Knock in RSDKv5/RSDK/Net/NetUdp.cpp: magic, type, room
MAGIC, JOIN, JOINED = 0x4B53, 5, 6
KNOCK_SIZE, SILENT, PER_SECOND = 24, 60.0, 400


class Relay:
    def __init__(self, rooms):
        self.max_rooms = rooms
        self.rooms = {}  # number -> [address, address]
        self.peers = {}  # address -> [room number, last heard, second, packets in it]

    def forget(self, now):
        for address in [a for a, p in self.peers.items() if now - p[1] > SILENT]:
            number = self.peers.pop(address)[0]
            self.rooms[number].remove(address)
            if not self.rooms[number]:
                del self.rooms[number]

    def join(self, address, number, now):
        peer = self.peers.get(address)
        if peer and peer[0] == number:
            peer[1] = now
            return True
        if peer:  # the same console in a new room
            peer[1] = now - 2 * SILENT
            self.forget(now)
        room = self.rooms.get(number)
        if room is None:
            if len(self.rooms) >= self.max_rooms:
                return False
            room = self.rooms[number] = []
        if len(room) >= 2:
            return False
        room.append(address)
        self.peers[address] = [number, now, int(now), 0]
        return True

    def packet(self, data, address, now):
        """What to send and where: (data, address), or None."""
        if len(data) == KNOCK_SIZE:
            magic, kind, number = HEAD.unpack_from(data)
            if magic == MAGIC and kind == JOIN:
                if not self.join(address, number, now):
                    return None
                return data[:2] + bytes([JOINED]) + data[3:], address
        peer = self.peers.get(address)
        if peer is None or len(data) > 512:
            return None
        peer[1] = now
        if peer[2] != int(now):
            peer[2], peer[3] = int(now), 0
        peer[3] += 1
        if peer[3] > PER_SECOND:  # a match sends about 70
            return None
        for other in self.rooms[peer[0]]:
            if other != address:
                return data, other
        return None


def main():
    parser = argparse.ArgumentParser(description="Dedicated server for Sonic Mania 3DS netplay")
    parser.add_argument("--port", type=int, default=35018)
    parser.add_argument("--rooms", type=int, default=200, help="at most this many at once")
    args = parser.parse_args()
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind(("", args.port))
    sock.settimeout(5)
    relay = Relay(args.rooms)
    print("server on UDP port %d, waiting for consoles" % args.port, flush=True)
    try:  # nothing is sent: only the address the way out would use, the one that counts on a PC with several
        probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        probe.connect(("192.0.2.1", 9))
        print("address for consoles in this home: %s:%d" % (probe.getsockname()[0], args.port), flush=True)
        probe.close()
    except OSError:
        pass
    swept = shown = 0
    while True:
        try:
            data, address = sock.recvfrom(2048)
            now = time.monotonic()
            known = len(relay.peers)
            out = relay.packet(data, address, now)
            if len(relay.peers) > known:
                print("a console came in from %s, room %d of 2" % (address[0], len(relay.rooms[relay.peers[address][0]])), flush=True)
            if out:
                sock.sendto(*out)
        except socket.timeout:
            now = time.monotonic()
        except OSError:  # Windows: a console that left
            continue
        if now - swept > 5:
            swept = now
            relay.forget(now)
            if len(relay.rooms) != shown:
                shown = len(relay.rooms)
                print("rooms: %d" % shown, flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
