"""Bridge against fake lamps that speak the real Tuya LAN protocol (3.3 and 3.5), on this computer only.
    pip install tinytuya && python tools/tests/test_wall_lights.py"""
import hmac
import json
import os
import socket
import struct
import sys
import threading
import time
from hashlib import sha256

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "wall_lights"))
import tinytuya
from tinytuya.core import header as H
from tinytuya.core.crypto_helper import AESCipher
from tinytuya.core.message_helper import TuyaMessage, pack_message, parse_header, unpack_message
import wall_lights as wl

KEY = b"0123456789abcdef"


class FakeLamp(threading.Thread):
    """Answers every command after `delay`; keeps its data points and the times of the live colours."""

    def __init__(self, version, delay=0.03):
        super().__init__(daemon=True)
        self.version, self.delay = version, delay
        self.dps = {"20": False, "21": "white", "22": 500, "23": 200, "24": "000003e803e8", "25": "scene"}
        self.start_dps = dict(self.dps)
        self.colours, self.clients, self.errors, self.kill = [], 0, [], False
        self.srv = socket.create_server(("127.0.0.1", 0))
        self.port = self.srv.getsockname()[1]

    def run(self):
        while True:
            c, _ = self.srv.accept()
            self.clients += 1
            try:
                self.serve(c)
            except OSError:
                pass
            except Exception as e:
                self.errors.append(repr(e))
            c.close()

    def reply(self, c, msg, key, obj, iv=None):
        body = b"" if obj is None else (obj if isinstance(obj, bytes) else json.dumps(obj).encode())
        if self.version == 3.5:
            c.sendall(pack_message(TuyaMessage(msg.seqno, msg.cmd, 0, body, 0, True, H.PREFIX_6699_VALUE, True), hmac_key=key))
        else:
            body = AESCipher(key).encrypt(body, False) if body else b""
            c.sendall(pack_message(TuyaMessage(msg.seqno, msg.cmd, 0, struct.pack(">I", 0) + body, 0, True, H.PREFIX_55AA_VALUE, None)))

    def serve(self, c):
        key, buf, local = KEY, b"", b""
        remote = b"fedcba9876543210"
        while True:
            data = c.recv(4096)
            if not data:
                return
            buf += data
            while len(buf) >= 24:
                h = parse_header(buf)
                if len(buf) < h.total_length:
                    break
                frame, buf = buf[:h.total_length], buf[h.total_length:]
                m = unpack_message(frame, hmac_key=key if self.version == 3.5 else None, header=h, no_retcode=True)
                assert m.crc_good, "bad checksum"
                if m.cmd == 3:
                    local = m.payload
                    body = remote + hmac.new(KEY, local, sha256).digest()
                    c.sendall(pack_message(TuyaMessage(1, 4, 0, body, 0, True, H.PREFIX_6699_VALUE, True), hmac_key=KEY))
                    continue
                if m.cmd == 5:
                    assert m.payload == hmac.new(KEY, remote, sha256).digest(), "bad session check"
                    x = bytes(a ^ b for a, b in zip(local, remote))
                    key = AESCipher(KEY).encrypt(x, use_base64=False, pad=False, iv=local[:12])[12:28]
                    continue
                p = m.payload
                if p[:3] in (b"3.3", b"3.5"):
                    p = p[15:]
                if self.version == 3.3 and p:
                    p = AESCipher(KEY).decrypt(p, False).encode()
                if m.cmd == 9:
                    self.reply(c, m, key, None)
                    continue
                q = json.loads(p or b"{}")
                dps = q.get("dps") or q.get("data", {}).get("dps") if isinstance(q, dict) else None
                time.sleep(self.delay)
                if m.cmd in (7, 13):
                    self.dps.update(dps)
                    if "28" in dps:
                        self.colours.append((time.monotonic(), dps["28"]))
                    self.reply(c, m, key, None)
                else:
                    self.reply(c, m, key, {"dps": {k: v for k, v in self.dps.items() if k != "28"}})
                if self.kill:
                    self.kill = False
                    return


def packet(universe, seq, edges):
    """Same bytes as SyncBox::send_e131_()."""
    data = bytes(v for e in edges for v in e)
    dmx, total = 1 + len(data), 125 + 1 + len(data)
    p = bytearray(126)
    p[1] = 0x10
    p[4:16] = b"ASC-E1.17\0\0\0"
    p[16:18] = struct.pack(">H", 0x7000 | (total - 16))
    p[21] = 4
    p[38:40] = struct.pack(">H", 0x7000 | (total - 38))
    p[43] = 2
    p[108], p[111] = 100, seq & 255
    p[113:115] = struct.pack(">H", universe)
    p[115:117] = struct.pack(">H", 0x7000 | (total - 115))
    p[117], p[118], p[122] = 2, 0xA1, 1
    p[123:125] = struct.pack(">H", dmx)
    return bytes(p) + data


def main():
    import logging
    logging.basicConfig(level=logging.INFO, format="%(relativeCreated)d %(message)s")
    lamps = {"left": FakeLamp(3.3), "right": FakeLamp(3.5)}
    for l in lamps.values():
        l.start()
    port = 45568
    cfg = {"universe": 11, "port": port, "lamps": [
        {"name": n, "edge": n, "ip": "127.0.0.1", "id": "x" * 20, "key": KEY.decode(), "version": l.version}
        for n, l in lamps.items()]}

    def factory(c):
        d = tinytuya.BulbDevice(c["id"], c["ip"], c["key"], version=c["version"], persist=True, connection_timeout=2,
                                connection_retry_limit=1, connection_retry_delay=0, port=lamps[c["name"]].port)
        d.set_socketNODELAY(True)
        return d

    # parser: rejects rubbish, late packets are recognised over the 255 -> 0 step
    good = packet(11, 5, [(1, 2, 3)] * 4)
    assert wl.parse_e131(good) == (11, 5, bytes((1, 2, 3)) * 4)
    assert all(wl.parse_e131(good[:n]) is None for n in range(len(good)))
    assert wl.is_old(5, 5) and wl.is_old(250, 3) and not wl.is_old(3, 250) and not wl.is_old(6, 5)

    wl.STREAM_TIMEOUT = 1.0
    b = wl.Bridge(cfg, device_factory=factory)
    b.start()
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    seq = 0

    def stream(seconds, colour):
        nonlocal seq
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            l, r = colour(time.monotonic())
            s.sendto(packet(11, seq, [l, (9, 9, 9), r, (9, 9, 9)]), ("127.0.0.1", port))
            s.sendto(packet(12, seq, [(255, 255, 255)] * 4), ("127.0.0.1", port))   # someone else's universe
            seq += 1
            time.sleep(0.05)

    stream(2.0, lambda t: ((int(t * 400) % 256, 0, 0), (0, 0, int(t * 400) % 256)))
    moved = {n: len(l.colours) for n, l in lamps.items()}
    stream(1.0, lambda t: ((255, 0, 0), (0, 0, 255)))
    for n, hue in (("left", "0000"), ("right", "00f0")):
        l = lamps[n]
        assert moved[n] > 15, (n, moved[n])
        assert l.colours[-1][1] == "0" + hue + "03e8" + "03e8" + "00000000", (n, l.colours[-1][1])
        assert l.dps["20"] is True and l.dps["21"] == "music"
    print("live colours in 2 s:", moved)

    # delay from the packet to the colour in the lamp, through a hard change
    delays = {}
    for i in range(8):
        c = (0, 255, 0) if i % 2 == 0 else (255, 0, 255)
        t0 = time.monotonic()
        stream(0.25, lambda t: (c, c))
        for n, l in lamps.items():
            delays.setdefault(n, []).append(next(t for t, _ in l.colours if t >= t0) - t0)
    print("packet -> lamp (with 30 ms inside the fake lamp): " + ", ".join(
        "%s %.0f ms worst" % (n, max(d) * 1000) for n, d in delays.items()))
    assert all(max(d) < 0.15 for d in delays.values())

    # the lamp drops the connection: the bridge comes back by itself
    lamps["left"].kill = True
    stream(3.0, lambda t: ((int(t * 400) % 256, 0, 0), (0, 0, 255)))
    assert lamps["left"].clients >= 2 and time.monotonic() - lamps["left"].colours[-1][0] < 0.3

    # the box goes off: every lamp gets its own state back
    time.sleep(3.5)
    for n, l in lamps.items():
        now = {k: v for k, v in l.dps.items() if k in l.start_dps}
        assert now == l.start_dps, (n, now)
        assert not l.errors, l.errors
    b.stop()
    print("all good")


if __name__ == "__main__":
    main()
