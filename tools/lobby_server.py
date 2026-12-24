#!/usr/bin/env python3
"""UDP lobby and relay server for Marvel vs. Capcom 2 PS Vita online versus (Python 3.7+)."""
import argparse
import asyncio
import os
import socket
import struct
import time

VERSION = 1

HELLO, WELCOME, CREATE, CREATED, LIST, ROOMS, JOIN, PEER, ERROR, LEAVE, KEEP, RELAY, PING, PONG = range(1, 15)

ERR_NO_ROOM, ERR_FULL, ERR_UNKNOWN = 1, 2, 3

MODE_P2P, MODE_RELAY = 0, 1
MODE_NAMES = ("peer to peer", "server relay")

CLIENT_TIMEOUT = 15.0      # seconds without a packet: the console is gone
ONLINE_FOR = 300.0         # seconds an address counts as online after it used the lobby
MAX_ONLINE = 65536         # addresses kept for the count
SESSION_TIMEOUT = 60.0     # seconds without relayed traffic: the session is dropped
MAX_CLIENTS = 2048
MAX_ROOMS = 512
MAX_LISTED = 16
MAX_PACKET = 1400
PEER_AGAIN = (0.25, 0.6)   # seconds: PEER goes three times (UDP loses packets)
PEER_KEEP = 20.0           # seconds a PEER is sent again to a console that asks (keep, join, create)
# what a console's settings ("caps", such as v=01.20;fs=1;ms=-;su=1;nc=2) may hold
CAPS_CHARS = frozenset(b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.=;_-")
NO_ADDRESS = socket.inet_aton("0.0.0.0") + struct.pack("<H", 0)


def log(msg):
    print(time.strftime("%Y-%m-%d %H:%M:%S"), msg, flush=True)


def header(kind):
    return bytes((ord("M"), ord("V"), VERSION, kind))


def short_text(b, limit):
    b = b[:limit]
    return bytes((len(b),)) + b


def read_text(data, off):
    if off >= len(data):
        raise ValueError("short packet")
    n = data[off]
    if off + 1 + n > len(data):
        raise ValueError("short text")
    return data[off + 1:off + 1 + n], off + 1 + n


def clean_caps(b):
    return bytes(ch for ch in b if ch in CAPS_CHARS)[:96]


def who(c):
    """A console as the log names it: its random id, never its address."""
    return "console %08x" % c.cid


class Client:
    def __init__(self, cid, addr, local_ip, local_port, caps):
        self.cid = cid
        self.addr = addr
        self.local_ip = local_ip
        self.local_port = local_port
        self.caps = caps
        self.seen = time.monotonic()
        self.room = None
        self.peer_pkt = None     # the PEER it was sent, again while it may have been lost
        self.peer_until = 0.0


class Room:
    def __init__(self, rid, num, mode, host):
        self.rid = rid
        self.num = num
        self.mode = mode
        self.host = host
        self.created = time.monotonic()


class Session:
    def __init__(self, sid, host, guest):
        self.sid = sid
        self.addrs = [host.addr, guest.addr]   # by role: 0 host, 1 guest
        self.seen = time.monotonic()
        self.relayed = 0


class Lobby(asyncio.DatagramProtocol):
    def __init__(self):
        self.clients = {}    # cid -> Client
        self.rooms = {}      # rid -> Room
        self.sessions = {}   # sid -> Session
        self.online = {}     # public IP -> when it last used the lobby (memory only, never logged)
        self.transport = None

    def seen_online(self, addr):
        if addr[0] in self.online or len(self.online) < MAX_ONLINE:
            self.online[addr[0]] = time.monotonic()

    def online_count(self):
        now = time.monotonic()
        return min(sum(1 for t in self.online.values() if now - t <= ONLINE_FOR), 0xFFFF)

    def connection_made(self, transport):
        self.transport = transport

    def send(self, addr, data):
        if self.transport and len(data) <= MAX_PACKET:
            self.transport.sendto(data, addr)

    def error(self, addr, code, text):
        self.send(addr, header(ERROR) + bytes((code,)) + short_text(text.encode(), 120))

    def new_id(self, table):
        while True:
            i = struct.unpack("<I", os.urandom(4))[0]
            if i and i not in table:
                return i

    def drop_room_of(self, c):
        if c.room is not None:
            r = self.rooms.pop(c.room, None)
            if r:
                log("room %d closed (host %s)" % (r.num, who(c)))
            c.room = None

    def free_number(self):
        used = {r.num for r in self.rooms.values()}
        n = 1
        while n in used:
            n += 1
        return n

    def created_packet(self, r):
        return header(CREATED) + struct.pack("<IHB", r.rid, r.num, r.mode)

    def datagram_received(self, data, addr):
        try:
            self.handle(data, addr)
        except (ValueError, struct.error, IndexError):
            pass   # a malformed packet: ignored

    def handle(self, data, addr):
        if len(data) < 4 or data[0] != ord("M") or data[1] != ord("V") or data[2] != VERSION:
            return
        kind = data[3]
        if kind == RELAY:
            self.relay(data, addr)
            return
        if kind == PING:   # cid and the console's time, back as they came (known console or not), and the count
            if len(data) >= 12:
                self.send(addr, header(PONG) + data[4:12] + struct.pack("<H", self.online_count()))
            return
        if len(data) < 8:
            return
        cid = struct.unpack_from("<I", data, 4)[0]
        if kind == HELLO:
            self.hello(cid, data, addr)
            return
        c = self.clients.get(cid)
        if c is None or c.addr != addr:
            # unknown, or a packet from another address than the hello's:
            # ask for a new hello (the console's NAT mapping may have changed)
            self.error(addr, ERR_UNKNOWN, "unknown console")
            return
        c.seen = time.monotonic()
        if c.peer_pkt and time.monotonic() < c.peer_until and kind in (KEEP, CREATE, JOIN):
            self.send(addr, c.peer_pkt)   # its PEER may have been lost: again
            return
        if kind == KEEP:
            return
        if kind in (CREATE, LIST, JOIN):
            self.seen_online(addr)
        if kind == CREATE:
            r = self.rooms.get(c.room)
            if r:   # its CREATED was lost: the same room again
                self.send(addr, self.created_packet(r))
                return
            self.drop_room_of(c)
            if len(self.rooms) >= MAX_ROOMS:
                self.error(addr, ERR_FULL, "the lobby is full")
                return
            mode = MODE_RELAY if len(data) > 8 and data[8] == MODE_RELAY else MODE_P2P   # an older console sends none
            rid = self.new_id(self.rooms)
            r = Room(rid, self.free_number(), mode, c)
            self.rooms[rid] = r
            c.room = rid
            self.send(addr, self.created_packet(r))
            log("room %d opened (%s) by %s" % (r.num, MODE_NAMES[mode], who(c)))
        elif kind == LIST:
            self.send_rooms(c)
        elif kind == JOIN:
            rid = struct.unpack_from("<I", data, 8)[0]
            r = self.rooms.get(rid)
            if r is None or r.host is c or r.host.cid not in self.clients:
                self.error(addr, ERR_NO_ROOM, "the room is closed")
                return
            self.pair(r, c)
        elif kind == LEAVE:
            self.drop_room_of(c)
            c.peer_pkt = None   # it left that pairing too

    def hello(self, cid, data, addr):
        if cid == 0:
            return
        local_ip = socket.inet_ntoa(data[8:12])
        local_port = struct.unpack_from("<H", data, 12)[0]
        _, off = read_text(data, 14)   # the name: empty from current consoles, never kept
        caps, off = read_text(data, off)
        caps = clean_caps(caps)
        c = self.clients.get(cid)
        if c is None:
            if len(self.clients) >= MAX_CLIENTS:
                self.error(addr, ERR_FULL, "the lobby is full")
                return
            c = Client(cid, addr, local_ip, local_port, caps)
            self.clients[cid] = c
            log("hello from %s (%s) %s" % (who(c), "behind a router" if local_ip != addr[0] else "no router",
                                           caps.decode()))
        else:
            c.addr, c.local_ip, c.local_port, c.caps = addr, local_ip, local_port, caps
            c.peer_pkt = None   # a new hello: back in the lobby
        c.seen = time.monotonic()
        self.seen_online(addr)   # it opened the lobby
        self.send(addr, header(WELCOME) + struct.pack("<I", cid) + socket.inet_aton(addr[0]) + struct.pack("<H", addr[1]))

    def send_rooms(self, c):
        out = b""
        n = 0
        for r in sorted(self.rooms.values(), key=lambda r: r.num):
            if r.host is c:
                continue
            # the label: the room's number, "R" after it for a relay room
            label = str(r.num).encode() + (b"R" if r.mode == MODE_RELAY else b"")
            item = struct.pack("<I", r.rid) + short_text(label, 32) + short_text(r.host.caps, 96)
            if n >= MAX_LISTED or 5 + len(out) + len(item) > MAX_PACKET:
                break
            out += item
            n += 1
        self.send(c.addr, header(ROOMS) + bytes((n,)) + out)

    def peer_packet(self, sid, role, other, mode):
        """The other console's addresses (none in a relay room), an empty
        name (players have none), its settings and the room's mode."""
        if mode == MODE_RELAY:
            addrs = NO_ADDRESS + NO_ADDRESS
        else:
            addrs = (socket.inet_aton(other.addr[0]) + struct.pack("<H", other.addr[1])
                     + socket.inet_aton(other.local_ip) + struct.pack("<H", other.local_port))
        return (header(PEER) + struct.pack("<IB", sid, role) + addrs
                + short_text(b"", 32) + short_text(other.caps, 96) + bytes((mode,)))

    def pair(self, r, guest):
        host = r.host
        self.rooms.pop(r.rid, None)
        host.room = None
        self.drop_room_of(guest)
        sid = self.new_id(self.sessions)
        self.sessions[sid] = Session(sid, host, guest)
        until = time.monotonic() + PEER_KEEP
        host.peer_pkt, host.peer_until = self.peer_packet(sid, 0, guest, r.mode), until
        guest.peer_pkt, guest.peer_until = self.peer_packet(sid, 1, host, r.mode), until
        loop = asyncio.get_running_loop()
        for c in (host, guest):
            self.send(c.addr, c.peer_pkt)
            for delay in PEER_AGAIN:
                loop.call_later(delay, lambda c=c: self.send(c.addr, c.peer_pkt) if c.peer_pkt else None)
        log("session %08x: room %d (%s), host %s, guest %s" % (sid, r.num, MODE_NAMES[r.mode], who(host), who(guest)))

    def relay(self, data, addr):
        if len(data) < 9:
            return
        sid, role = struct.unpack_from("<IB", data, 4)
        s = self.sessions.get(sid)
        if s is None or role > 1:
            return
        # the sender's address may differ from the hello's (another NAT
        # mapping): the session id, which only the two consoles know, is
        # what identifies it
        s.addrs[role] = addr
        s.seen = time.monotonic()
        s.relayed += 1
        if s.relayed == 1:
            log("session %08x: relayed through the server" % sid)
        self.send(s.addrs[1 - role], data)

    def expire(self):
        now = time.monotonic()
        for cid, c in list(self.clients.items()):
            if now - c.seen > CLIENT_TIMEOUT:
                self.drop_room_of(c)
                del self.clients[cid]
        for sid, s in list(self.sessions.items()):
            if now - s.seen > SESSION_TIMEOUT:
                del self.sessions[sid]
        for ip, t in list(self.online.items()):
            if now - t > ONLINE_FOR:
                del self.online[ip]


async def main():
    ap = argparse.ArgumentParser(description="Lobby server for Marvel vs. Capcom 2")
    env_port = os.environ.get("SERVER_PORT") or os.environ.get("PORT")
    ap.add_argument("--port", type=int, default=int(env_port) if env_port and env_port.isdigit() else 25668)
    ap.add_argument("--bind", default="0.0.0.0")
    args = ap.parse_args()
    loop = asyncio.get_running_loop()
    lobby = Lobby()
    await loop.create_datagram_endpoint(lambda: lobby, local_addr=(args.bind, args.port))
    log("lobby on udp %s:%d" % (args.bind, args.port))
    while True:
        await asyncio.sleep(2.0)
        lobby.expire()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
