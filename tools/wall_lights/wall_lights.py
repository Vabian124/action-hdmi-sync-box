#!/usr/bin/env python3
"""Edge colours of the HDMI sync box (E1.31, satellite `mode: sides`) -> Tuya lamps over the LAN.

    pip install tinytuya
    python wall_lights.py lamps.json            run the bridge
    python wall_lights.py lamps.json --probe    show how fast each lamp answers, change nothing permanently
    python wall_lights.py lamps.json --listen   only print the colours that arrive, without touching a lamp

Can also run inside another program:  bridge = Bridge(config); bridge.start(); ...; bridge.stop()
"""
import argparse
import json
import logging
import select
import socket
import struct
import threading
import time

log = logging.getLogger("wall_lights")

EDGES = ("left", "top", "right", "bottom")
STREAM_TIMEOUT = 3.0   # s without packets: the box is off, give the lamps back
ACK_TIMEOUT = 0.25     # s to wait for a lamp's answer before sending anyway
KEEPALIVE = 8.0        # s; Tuya devices drop a silent connection after about 30 s


def parse_e131(packet):
    """(universe, sequence, channel bytes) of an E1.31 data packet, or None."""
    if len(packet) < 126 or packet[4:16] != b"ASC-E1.17\0\0\0" or packet[18:22] != b"\0\0\0\x04":
        return None
    if packet[40:44] != b"\0\0\0\x02" or packet[117] != 0x02 or packet[125] != 0:
        return None
    count = struct.unpack(">H", packet[123:125])[0] - 1
    if count < 0 or len(packet) < 126 + count:
        return None
    return struct.unpack(">H", packet[113:115])[0], packet[111], packet[126:126 + count]


def is_old(sequence, last):
    """E1.31 rule: a packet up to 20 numbers behind the last one arrived late and must be ignored."""
    return last is not None and -20 < ((sequence - last + 128) % 256) - 128 <= 0


class Lamp(threading.Thread):
    """One lamp, one thread. Only the newest colour is kept, and a new one goes out after the lamp has answered the
    previous one, so a slow lamp skips colours instead of lagging behind more and more."""

    def __init__(self, cfg, device_factory=None):
        super().__init__(daemon=True, name="lamp-" + cfg["name"])
        if cfg["edge"] not in EDGES:
            raise ValueError("%s: edge must be one of %s" % (cfg["name"], ", ".join(EDGES)))
        self.cfg = cfg
        self.edge = EDGES.index(cfg["edge"])
        self.brightness = float(cfg.get("brightness", 1.0))
        self.min_change = int(cfg.get("min_change", 3))
        self.interval = 1.0 / float(cfg.get("max_rate", 15))
        self.music = cfg.get("mode", "music") == "music"
        self.factory = device_factory or self.make_device
        self.cond = threading.Condition()
        self.wanted = None       # newest colour; None = no stream
        self.stopping = False
        self.dev = None
        self.before = None       # lamp state to put back afterwards
        self.sent = 0
        self.ack_times = []

    def make_device(self):
        import tinytuya
        c = self.cfg
        dev = tinytuya.BulbDevice(c["id"], c["ip"], c["key"], version=float(c.get("version", 3.3)), persist=True,
                                  connection_timeout=3, connection_retry_limit=1, connection_retry_delay=1)
        dev.set_socketNODELAY(True)
        return dev

    # ---- called from the receiver
    def set_colour(self, rgb):
        rgb = tuple(min(255, int(v * self.brightness + 0.5)) for v in rgb)
        with self.cond:
            old = self.wanted
            black = rgb == (0, 0, 0)
            if old is not None and (rgb == old or (not black and max(abs(a - b) for a, b in zip(rgb, old)) < self.min_change)):
                return
            self.wanted = rgb
            self.cond.notify()

    def release(self):
        with self.cond:
            self.wanted = None
            self.cond.notify()

    def shutdown(self):
        with self.cond:
            self.stopping = True
            self.wanted = None
            self.cond.notify()

    # ---- lamp thread
    def connect(self):
        dev = self.factory()
        status = dev.status()
        dps = status.get("dps") if isinstance(status, dict) else None
        if not dps:
            dev.close()
            raise ConnectionError((status or {}).get("Error", "no answer"))
        if self.before is None:
            self.before = {k: dps[k] for k in ("20", "21", "22", "23", "24", "25") if k in dps}
        self.dev = dev
        # nowait: the library would wait seconds for a second message that not every lamp sends
        if not dps.get("20", True):
            dev.turn_on(nowait=True)
            self.drain(ACK_TIMEOUT)
        dev.set_mode("music" if self.music else "colour", nowait=True)
        self.drain(ACK_TIMEOUT)

    def drain(self, wait):
        """Reads away the lamp's answers. True = something arrived within `wait` seconds."""
        got = False
        while True:
            sock = getattr(self.dev, "socket", None)
            if sock is None:
                raise ConnectionError("connection lost")
            if not select.select([sock], [], [], 0 if got else wait)[0]:
                return got
            if not sock.recv(4096):
                raise ConnectionError("closed by the lamp")
            got = True

    def send(self, rgb):
        t = time.monotonic()
        # Music mode (DP 28) is meant for live colours; DP 24 is the lamp's saved colour and may be written to its flash.
        res = self.dev.set_music_colour(0, *rgb, nowait=True) if self.music else self.dev.set_colour(*rgb, nowait=True)
        if isinstance(res, dict) and res.get("Error"):
            raise ConnectionError(res["Error"])
        self.sent += 1
        if self.drain(ACK_TIMEOUT):
            self.ack_times = (self.ack_times + [time.monotonic() - t])[-200:]
        return t

    def restore(self):
        """Puts the lamp back as it was before the stream and closes the connection."""
        try:
            if self.before is not None:
                if self.dev is not None:
                    self.dev.close()
                self.dev = dev = self.factory()
                res = dev.set_multiple_values(self.before, nowait=True)
                if isinstance(res, dict) and res.get("Error"):
                    raise ConnectionError(res["Error"])
                answered = self.drain(1.0)
                dev.close()
                if not answered:
                    raise ConnectionError("no answer")
                log.info("%s: back to its own state", self.cfg["name"])
        except Exception as e:
            log.warning("%s: could not restore the lamp: %s", self.cfg["name"], e)
        self.before = None
        self.dev = None

    def run(self):
        shown = None
        last = 0.0
        pause = 1.0
        while True:
            with self.cond:
                if self.wanted is None or self.wanted == shown:
                    self.cond.wait(None if self.wanted is None and self.before is None and not self.stopping else 1.0)
                want, stopping = self.wanted, self.stopping
            if want is None:
                if self.before is not None or self.dev is not None:
                    self.restore()
                shown = None
                if stopping:
                    return
                continue
            try:
                if self.dev is None:
                    self.connect()
                    log.info("%s: connected", self.cfg["name"])
                    shown = None
                if want != shown:
                    last = self.send(want)
                    shown = want
                    pause = 1.0
                    rest = self.interval - (time.monotonic() - last)
                    if rest > 0:
                        time.sleep(rest)
                elif time.monotonic() - last > KEEPALIVE:
                    self.dev.heartbeat(nowait=True)
                    self.drain(ACK_TIMEOUT)
                    last = time.monotonic()
            except Exception as e:
                log.warning("%s: %s; next try in %.0f s", self.cfg["name"], e, pause)
                if self.dev is not None:
                    self.dev.close()
                self.dev = None
                shown = None
                time.sleep(pause)
                pause = min(pause * 2, 30.0)


class Bridge:
    def __init__(self, cfg, device_factory=None, on_colour=None):
        self.cfg = cfg
        self.universe = int(cfg.get("universe", 11))
        self.source = cfg.get("box_ip")
        self.lamps = [Lamp(c, device_factory and (lambda c=c: device_factory(c))) for c in cfg.get("lamps", [])]
        self.on_colour = on_colour
        self.running = False
        self.thread = None
        self.packets = 0

    def open_socket(self):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind(("", int(self.cfg.get("port", 5568))))
        group = "239.255.%d.%d" % (self.universe >> 8, self.universe & 255)
        try:
            s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                         socket.inet_aton(group) + socket.inet_aton(self.cfg.get("listen", "0.0.0.0")))
        except OSError as e:
            log.warning("multicast not available (%s); set wall_lights_server on the box to this server's address", e)
        s.settimeout(0.5)
        return s

    def start(self):
        self.sock = self.open_socket()
        self.running = True
        for lamp in self.lamps:
            lamp.start()
        self.thread = threading.Thread(target=self.receive, daemon=True, name="e131")
        self.thread.start()

    def stop(self):
        self.running = False
        self.thread.join()
        for lamp in self.lamps:
            lamp.shutdown()
        for lamp in self.lamps:
            lamp.join(10)

    def receive(self):
        last_seq, last_time, active = None, 0.0, False
        while self.running:
            try:
                packet, addr = self.sock.recvfrom(1500)
            except socket.timeout:
                packet = None
            now = time.monotonic()
            data = parse_e131(packet) if packet and (not self.source or addr[0] == self.source) else None
            if data and data[0] == self.universe and len(data[2]) >= 12:
                if active and is_old(data[1], last_seq):
                    continue
                last_seq, last_time = data[1], now
                self.packets += 1
                if not active:
                    active = True
                    log.info("stream from %s", addr[0])
                edges = [tuple(data[2][i:i + 3]) for i in range(0, 12, 3)]
                if self.on_colour:
                    self.on_colour(edges)
                for lamp in self.lamps:
                    lamp.set_colour(edges[lamp.edge])
            elif active and now - last_time > STREAM_TIMEOUT:
                active, last_seq = False, None
                log.info("stream stopped")
                for lamp in self.lamps:
                    lamp.release()
        self.sock.close()


def probe(cfg, seconds=5.0):
    for c in cfg["lamps"]:
        lamp = Lamp(c)
        try:
            lamp.connect()
            print("%s: connected, data points %s" % (c["name"], sorted(lamp.before)))
            end, i = time.monotonic() + seconds, 0
            while time.monotonic() < end:
                lamp.send(((255, 0, 0), (0, 255, 0), (0, 0, 255))[i // 5 % 3] if i % 5 else (255, 255, 255))
                i += 1
            t = sorted(lamp.ack_times)
            if t:
                print("  %d colours in %.0f s, answer after %.0f ms (median), %.0f ms (slowest 5%%)"
                      % (i, seconds, t[len(t) // 2] * 1000, t[int(len(t) * 0.95)] * 1000))
            else:
                print("  the lamp never answered; if its colour did not change either, use \"mode\": \"colour\"")
        except Exception as e:
            print("%s: %s" % (c["name"], e))
        finally:
            lamp.restore()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("config")
    ap.add_argument("--probe", action="store_true")
    ap.add_argument("--listen", action="store_true")
    a = ap.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(message)s")
    with open(a.config, encoding="utf-8") as f:
        cfg = json.load(f)
    if a.probe:
        return probe(cfg)
    show = None
    if a.listen:
        cfg = dict(cfg, lamps=[])
        show = lambda e: print("  ".join("%s #%02X%02X%02X" % ((n,) + c) for n, c in zip(EDGES, e)))
    bridge = Bridge(cfg, on_colour=show)
    bridge.start()
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        bridge.stop()


if __name__ == "__main__":
    main()
