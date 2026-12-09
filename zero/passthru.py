#!/usr/bin/env python3
"""8-Series EQ capture: a Raspberry Pi 4 sits between the recorder and the real iCON Platform M+ and logs both ways.

- The Pi 4's USB-C port is the iCON gadget (icon-gadget.sh, ALSA card id 'eqgadget'): the recorder sees an iCON.
- The real iCON plugs into one of the Pi 4's USB-A ports (found by its USB id 1d03:011c).
- Every byte is forwarded straight away in both directions; complete messages are also decoded and logged:
    REC>  recorder -> iCON  (display text, LEDs, rings, queries)
    ICON> iCON -> recorder  (buttons, knobs, handshake replies)
  Log: $EQ8_LOGDIR/pass-YYYYmmdd-HHMMSS-<boot>.log (default /boot/firmware/eq8/logs).
- HTTP on port 8888: GET /log?n=200, GET /status, POST /send (hex bytes, injected towards the recorder as if the
  iCON sent them; logged as INJ>), POST /replug (recorder reconnects). Nothing else is sent on its own, except the
  MCU handshake reply and a gadget re-plug when the real iCON comes back after being unplugged.
Reuses Parser and describe() from eqlogger.py (same folder).
"""
import glob, http.server, json, os, select, sys, threading, time
from collections import deque

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from eqlogger import Parser, describe, mcu_reply  # noqa: E402

LOGDIR = os.environ.get("EQ8_LOGDIR", "/boot/firmware/eq8/logs")
lock = threading.Lock()
recent = deque(maxlen=20000)
stats = {"gadget": None, "icon": None, "rec_to_icon": 0, "icon_to_rec": 0, "last": None, "started": time.time(),
         "sel": [None] * 8,      # SEL LEDs as the 888 last set them: lit = that strip's channel screen is open
         "lcd": None}            # the 2x56 iCON display as the 888 last wrote it (e.g. "Ch1-8" or "Ch 1" at 0x38)
lcd = [" "] * 112


def track(msg):
    """Keep what the 888 shows on the iCON: SEL LEDs and display text (2026-12-08: a blind SEL closed an open
    channel screen and a take-over then swept the mixer screen instead)."""
    if len(msg) == 3 and msg[0] == 0x90 and 0x18 <= msg[1] <= 0x1F:
        stats["sel"][msg[1] - 0x18] = msg[2] > 0
    elif len(msg) > 7 and msg[:6] == [0xF0, 0x00, 0x00, 0x66, 0x14, 0x12]:
        off = msg[6]
        for k, b in enumerate(msg[7:-1]):
            if off + k < 112:
                lcd[off + k] = chr(b) if 32 <= b < 127 else " "
        stats["lcd"] = "".join(lcd)
logf = None
to_rec = None          # fd of the gadget (towards the recorder) while bridging


def log(tag, data, note=""):
    t = time.time()
    line = "%s.%03d %-5s %-40s %s" % (time.strftime("%H:%M:%S", time.localtime(t)), int(t * 1000) % 1000,
                                      tag, " ".join("%02X" % b for b in data), note)
    with lock:
        recent.append(line)
        if logf:
            logf.write(line + "\n"); logf.flush()


def card_by_id(card_id):
    for f in glob.glob("/proc/asound/card*/id"):
        if open(f).read().strip() == card_id:
            return f.split("/")[3][4:]
    return None


def card_by_usbid(usbid):
    for f in glob.glob("/proc/asound/card*/usbid"):
        if open(f).read().strip().lower() == usbid:
            return f.split("/")[3][4:]
    return None


GADGET = "/sys/kernel/config/usb_gadget/icon/UDC"


def replug_gadget():
    """Make the recorder see the 'iCON' unplugged and plugged back in, so it runs its whole connect sequence again
    (handshake, '<model> Connecting', track names, LEDs). Used when the real iCON comes back after a power cycle:
    the gadget stayed connected, so the recorder never knew and the iCON was left on its own menu (2026-12-08)."""
    try:
        udc = open(GADGET).read().strip() or os.listdir("/sys/class/udc")[0]
        with open(GADGET, "w") as f: f.write("\n")
        time.sleep(1.0)
        with open(GADGET, "w") as f: f.write(udc + "\n")
        log("--", b"", f"re-plugged the gadget ({udc}) so the recorder reconnects")
    except OSError as e:
        log("!!", b"", f"gadget re-plug failed: {e}")


def rawmidi(n):
    p = f"/dev/snd/midiC{n}D0" if n is not None else None
    return p if p and os.path.exists(p) else None


def run():
    icon_was_lost = False
    while True:
        g, i = rawmidi(card_by_id("eqgadget")), rawmidi(card_by_usbid("1d03:011c"))
        stats["gadget"], stats["icon"] = g, i
        if not (g and i):
            if g and not i:
                icon_was_lost = True          # recorder side up, iCON missing: re-plug once the iCON is back
            time.sleep(0.2); continue
        try:
            gfd = os.open(g, os.O_RDWR | os.O_NONBLOCK)
            ifd = os.open(i, os.O_RDWR | os.O_NONBLOCK)
        except OSError as e:
            log("!!", b"", f"open failed: {e}"); time.sleep(2); continue
        global to_rec
        to_rec = gfd
        log("--", b"", f"bridging recorder {g} <-> iCON {i}")
        if icon_was_lost:
            icon_was_lost = False
            for fd in (gfd, ifd):
                os.close(fd)
            to_rec = None
            replug_gadget(); time.sleep(1.5); continue           # reopen both once the gadget is back
        side = {gfd: ("REC>", ifd, Parser(), {}, "rec_to_icon"), ifd: ("ICON>", gfd, Parser(), {}, "icon_to_rec")}
        try:
            while True:
                r, _, _ = select.select([gfd, ifd], [], [], 1.0)
                for fd in r:
                    chunk = os.read(fd, 1024)
                    if not chunk:
                        continue
                    tag, other, parser, state, key = side[fd]
                    os.write(other, chunk)                      # forward first, log after
                    for b in chunk:
                        for msg in parser.feed(b):
                            stats[key] += 1; stats["last"] = time.time()
                            if tag == "REC>":
                                track(msg)
                                # The real iCON never answers the recorder's MCU device query through the Pi (logs
                                # 2026-12-07/08: "Connect Failed", no track names), so the Pi answers it, as the
                                # Zero's logger does; the recorder then finishes connecting.
                                reply = mcu_reply(msg)
                                if reply:
                                    os.write(gfd, bytes(reply))
                                    log("->", reply, "MCU handshake reply from the Pi")
                            log(tag, msg, describe(msg, state))
        except OSError as e:
            log("!!", b"", f"device lost: {e}")
        finally:
            to_rec = None
            for fd in (gfd, ifd):
                try: os.close(fd)
                except OSError: pass
            time.sleep(0.5)


class API(http.server.BaseHTTPRequestHandler):
    def _reply(self, code, body, ctype="text/plain"):
        b = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype + "; charset=utf-8")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers(); self.wfile.write(b)

    def do_GET(self):
        if self.path.startswith("/log"):
            n = 200
            if "n=" in self.path:
                try: n = int(self.path.split("n=")[1].split("&")[0])
                except ValueError: pass
            with lock:
                lines = list(recent)[-n:]
            return self._reply(200, "\n".join(lines) + "\n")
        if self.path.startswith("/status"):
            return self._reply(200, json.dumps(stats), "application/json")
        if self.path in ("/", "/eq.html"):
            # The EQ page, installed next to this script; it then talks to this same address.
            try:
                with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "eq.html"), "rb") as f:
                    return self._reply(200, f.read().decode(), "text/html")
            except OSError:
                return self._reply(404, "eq.html not installed\n")
        self._reply(404, "not found\n")

    def do_POST(self):
        if self.path.startswith("/replug"):                 # make the recorder reconnect (redraws the iCON)
            threading.Thread(target=replug_gadget, daemon=True).start()
            return self._reply(200, "ok\n")
        if not self.path.startswith("/send"):
            return self._reply(404, "not found\n")
        raw = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
        try:
            data = [int(x, 16) for x in raw.replace(",", " ").split()]
            if not data or any(not 0 <= x <= 255 for x in data):
                raise ValueError("bytes 00-FF")
            if to_rec is None:
                raise RuntimeError("not bridging")
            os.write(to_rec, bytes(data))
            log("INJ>", data, "injected towards recorder")
            return self._reply(200, "ok\n")
        except Exception as e:
            return self._reply(400, f"error: {e}\n")

    def log_message(self, *a):
        pass


def main():
    global logf
    os.makedirs(LOGDIR, exist_ok=True)
    boot = open("/proc/sys/kernel/random/boot_id").read()[:8]
    logf = open(os.path.join(LOGDIR, time.strftime("pass-%Y%m%d-%H%M%S-") + boot + ".log"), "a")
    log("--", b"", "passthru start")
    threading.Thread(target=run, daemon=True).start()
    http.server.ThreadingHTTPServer(("0.0.0.0", 8888), API).serve_forever()


if __name__ == "__main__":
    main()
