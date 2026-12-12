#!/usr/bin/env python3
"""Stage 1 for 8-Series EQ: play a second iCON Platform M+ towards the 888 (or Scorpio, 833) and log everything.

- Reads every MIDI byte the 888 sends to the gadget, decodes it (HUI-style zone/port, knobs, SysEx incl.
  display text) and writes it to /var/log/eq8/midi-YYYYmmdd-HHMMSS.log, one line per message.
- Answers the HUI ping (90 00 00 -> 90 00 7F) so the 888 sees a live surface. Turn off with --no-ping.
- Answers the Mackie Control handshake (device query -> connection query -> confirmation), which the 888
  turned out to need (2026-12-07). Turn off with --no-handshake.
- Small HTTP API on port 8888 (Wi-Fi), standard library only:
    GET  /log?n=200          last n log lines (text)
    GET  /status             JSON: device, counts, last message time, SEL LEDs (sel) and display text (lcd)
    POST /send   body: hex   send raw MIDI to the 888, e.g. "B0 0F 00 B0 2F 41" (SEL 1 down)
    POST /replug             unplug/replug the gadget so the 888 reconnects (also done once at every start)
    POST /away?s=90          stay off the 888 for s seconds (power-cycle the iCON meanwhile: it gets channels 1-8)
    POST /back               come back from /away now
  Sending is never automatic: nothing but the ping reply goes out unless /send is called.
"""
import argparse, glob, http.server, json, os, re, select, threading, time
from collections import deque

LOGDIR = os.environ.get("EQ8_LOGDIR", "/var/log/eq8")
lock = threading.Lock()
recent = deque(maxlen=5000)
stats = {"device": None, "in_msgs": 0, "out_msgs": 0, "pings": 0, "last_in": None, "started": time.time(),
         "sel": [None] * 8,      # SEL LEDs as the 888 last set them: lit = that strip's channel screen is open
         "solo": [None] * 8,     # Solo LEDs: the 888 lights the strip of its selected channel on every controller
         "lcd": None}            # the 2x56 display as the 888 last wrote it ("Ch1-8" or "Ch 1" at 0x38)
lcd = [" "] * 112


def track(msg):
    """Keep what the 888 shows this controller: SEL LEDs and display text. The EQ page reads them from /status
    before and after pressing SEL, because SEL toggles (same as passthru.py, 2026-12-08)."""
    if len(msg) == 3 and msg[0] == 0x90 and 0x18 <= msg[1] <= 0x1F:
        stats["sel"][msg[1] - 0x18] = msg[2] > 0
    elif len(msg) == 3 and msg[0] == 0x90 and 0x08 <= msg[1] <= 0x0F:
        # In Individual mode each controller has its own channel screen, but the 888 shows its selected channel on
        # everyone's Solo LEDs (seen 2026-12-09 10:48 as the user changed channel on the iCON). The page follows it.
        stats["solo"][msg[1] - 0x08] = msg[2] > 0
    elif len(msg) > 7 and msg[:6] == [0xF0, 0x00, 0x00, 0x66, 0x14, 0x12]:
        off = msg[6]
        for k, b in enumerate(msg[7:-1]):
            if off + k < 112:
                lcd[off + k] = chr(b) if 32 <= b < 127 else " "
        stats["lcd"] = "".join(lcd)
dev_fd = None
logf = None


def find_device():
    """The gadget's rawmidi node: the ALSA card whose id is 'eqgadget' (set in icon-gadget.sh)."""
    for idf in glob.glob("/proc/asound/card*/id"):
        if open(idf).read().strip() == "eqgadget":
            n = idf.split("/")[3][4:]
            path = f"/dev/snd/midiC{n}D0"
            if os.path.exists(path):
                return path
    return None


def log(direction, data, note=""):
    t = time.time()
    line = "%s.%03d %s %-40s %s" % (time.strftime("%H:%M:%S", time.localtime(t)), int(t * 1000) % 1000,
                                    direction, " ".join("%02X" % b for b in data), note)
    with lock:
        recent.append(line)
        if logf:
            logf.write(line + "\n")
            logf.flush()


def describe(msg, state):
    """Human-readable note for one complete MIDI message. state keeps the last HUI zone per direction."""
    s = msg[0]
    if s == 0xF0:
        body = msg[1:-1]
        txt = "".join(chr(b) if 32 <= b < 127 else "." for b in body)
        return f"SYSEX len={len(msg)} text='{txt}'"
    kind, ch = s & 0xF0, (s & 0x0F) + 1
    if kind == 0xB0 and len(msg) == 3:
        cc, v = msg[1], msg[2]
        if cc == 0x0F:
            state["zone"] = v
            return f"zone {v}"
        if cc == 0x2F:
            z = state.get("zone")
            return f"zone {z} port {v & 0x0F} {'ON' if v & 0x40 else 'off'}"
        if 0x40 <= cc <= 0x47:
            return f"knob {cc - 0x3F} {'+' if v & 0x40 else '-'}{v & 0x3F}"
        if 0x10 <= cc <= 0x1B:
            return f"cc{cc:02X} (HUI vpot LED ring?) = {v}"
        if cc in (0x0C, 0x2C):
            return f"cc{cc:02X} (HUI LED zone/port?) = {v:02X}"
        return f"ch{ch} cc{cc:02X}={v}"
    if kind == 0x90 and len(msg) == 3:
        if msg[1] == 0 and msg[2] == 0:
            return "PING"
        return f"ch{ch} note {msg[1]} vel {msg[2]}"
    if kind == 0x80 and len(msg) == 3:
        return f"ch{ch} note-off {msg[1]}"
    if kind == 0xE0 and len(msg) == 3:
        return f"ch{ch} pitchbend (fader?) {msg[1] | (msg[2] << 7)}"
    if kind == 0xA0 and len(msg) == 3:
        return f"ch{ch} aftertouch (meter?) {msg[1]} {msg[2]}"
    return ""


def send(data):
    if dev_fd is None:
        raise RuntimeError("no MIDI device")
    os.write(dev_fd, bytes(data))
    stats["out_msgs"] += 1
    # Anything but band taps (90 26) and knob turns (B0 1x) can make the 888 redraw our mixer label (SEL, bank,
    # handshake): remember when, so check_drop() doesn't take our own redraw for the iCON dropping off.
    if not all((data[k] == 0x90 and data[k + 1] == 0x26) or (data[k] == 0xB0 and 0x10 <= data[k + 1] <= 0x17)
               for k in range(0, len(data) - 2, 3)) or len(data) % 3:
        drop["ours"] = time.time()


class Parser:
    """Splits a MIDI byte stream into messages (running status, SysEx, realtime)."""
    LEN = {0x80: 3, 0x90: 3, 0xA0: 3, 0xB0: 3, 0xC0: 2, 0xD0: 2, 0xE0: 3}

    def __init__(self):
        self.buf, self.running, self.sysex = [], None, None

    def feed(self, b):
        out = []
        if b >= 0xF8:                       # realtime, may appear anywhere
            out.append([b]); return out
        if self.sysex is not None:
            self.sysex.append(b)
            if b == 0xF7:
                out.append(self.sysex); self.sysex = None
            return out
        if b == 0xF0:
            self.sysex = [b]; return out
        if b & 0x80:
            self.running = b; self.buf = [b]
        else:
            if self.running is None:
                out.append([b]); return out  # stray data byte
            if not self.buf:
                self.buf = [self.running]
            self.buf.append(b)
        need = self.LEN.get(self.running & 0xF0, 1) if self.running and self.running < 0xF0 else 1
        if len(self.buf) >= need:
            out.append(self.buf); self.buf = []
        return out


# Mackie Control handshake. Seen 2026-12-07: the 888 sends "device query" F0 00 00 66 14 00 F7 (and the same to
# 0x15, the Extender) every 2 s, ten times, then shows "Connect Failed Please Power Cycle Control Surface".
# Protocol (Logic Control docs): surface answers 01 + 7-byte serial + 4-byte challenge; host answers 02 + serial
# + 4-byte response; surface confirms with 03 + serial. We act as the main unit (0x14) only.
MCU = [0xF0, 0x00, 0x00, 0x66, 0x14]
SERIAL = list(b"EQ8ZERO")
CHALLENGE = [0x01, 0x02, 0x03, 0x04]
stats["handshakes"] = 0


def mcu_reply(msg):
    if len(msg) < 7 or msg[:5] != MCU:
        return None
    cmd = msg[5]
    if cmd == 0x00:                                   # device query
        return MCU + [0x01] + SERIAL + CHALLENGE + [0xF7]
    if cmd == 0x02:                                   # host connection reply: accept whatever response it sends
        stats["handshakes"] += 1
        return MCU + [0x03] + SERIAL + [0xF7]
    if cmd == 0x13:                                   # firmware version request
        return MCU + [0x14] + list(b"V2.19") + [0xF7]
    return None


GADGET = "/sys/kernel/config/usb_gadget/icon/UDC"


EXT_LABEL = "Ch1-16"      # strip 1, row 2 of the mixer screen when the 888 joins us and the iCON into one surface
away = {"until": 0.0, "back": threading.Event()}
drop = {"ours": 0.0, "last": 0.0}
DROP_AWAY = 45            # s off the 888 after the iCON drops: it restarts in about 20 s and reconnects alone


BAND_RE = re.compile(r"EQ\s+(Low|Mid|High)")
scan = {"page": 0.0, "on": True, "lock": threading.Lock()}
stats["zscan"] = True          # tells the page the Zero cycles the bands itself (it then doesn't)
stats["bands"] = {}            # {"Ch 1": {"0": lcd, "1": lcd, "2": lcd}}: last display seen for each band
band_fresh = {"ok": False}     # the band label has been redrawn since the channel number last changed


def snap():
    """Keep the display as last seen for each band of the open channel, so the page gets all three bands from one
    /status read (the 888 only shows the lit band)."""
    # On a channel change the 888 sends the new channel's values first, then its number, then the band label: until
    # the band label is redrawn the display mixes the new channel with the old band name (wrong values on the page
    # for the other bands, 2026-12-09), so no snapshot then.
    l = stats.get("lcd") or ""
    ch = l[56:63].strip()
    m = BAND_RE.search(l[56 + 35:112])
    if ch.startswith("Ch ") and m and band_fresh["ok"]:
        b = str(["Low", "Mid", "High"].index(m.group(1)))
        bands = stats["bands"].get(ch)
        if bands is None:
            stats["bands"] = bands = {ch: {}}
            bands = bands[ch]
        bands[b] = l


def scanner():
    """Through the Zero (Individual mode) the 888 shows us only our lit band, so iCON changes to the other bands were
    seen only when we stepped to them. The page used to step them over Wi-Fi (~1 s a band, each request ~0.25 s to the
    Zero W, 2026-12-09); here it's ~0.25 s a band. Pauses for 2 s after any /send from the page, and while away."""
    while True:
        time.sleep(0.05)
        try:
            l = stats.get("lcd") or ""
            m = BAND_RE.search(l[56 + 35:112])
            if (not scan["on"] or dev_fd is None or not m or not l[56:63].startswith("Ch ")
                    or time.time() - scan["page"] < 2.0 or (stats.get("away_until") or 0) > time.time()):
                continue
            with scan["lock"]:                       # /status?hold=1 waits for a step in progress to finish
                if time.time() - scan["page"] < 2.0:
                    continue
                before = m.group(1)
                # Held 250 ms: the 888 ignored 30 ms taps (2026-12-09 10:29), and through the ESP32 about every other
                # exact 100 ms press (one band step per 0.95 s instead of 0.3 s, 2026-12-09 15:20).
                send([0x90, 0x26, 0x7F]); time.sleep(0.25); send([0x90, 0x26, 0x00])
                for _ in range(40):                  # the 888 answers in ~0.1 s
                    time.sleep(0.01)
                    m2 = BAND_RE.search((stats.get("lcd") or "")[56 + 35:112])
                    if m2 and m2.group(1) != before:
                        break
                time.sleep(0.12)                     # let the values for the new band arrive
        except Exception as e:
            log("!!", b"", f"scanner: {e}"); time.sleep(1)


def check_drop(msg):
    """The iCON dropping off the 888 (power cycle, cable, power dip) makes the 888 rewrite our mixer label ("Ch1-8",
    or just "Ch") ~20 s before the iCON reconnects; if we're still connected then, the 888 puts the iCON on 9-16
    (2026-12-08 21:45:30, 21:48:53; 2026-12-09 09:28:56). So when that label arrives and we didn't cause it, step off
    the 888 for DROP_AWAY s: the iCON reconnects alone on 1-8 and we return second with our own 1-8."""
    if not (len(msg) > 9 and msg[:7] == [0xF0, 0x00, 0x00, 0x66, 0x14, 0x12, 0x38]):
        return
    text = bytes(msg[7:-1]).decode("ascii", "replace")
    if not text.startswith("Ch") or text.startswith("Ch "):      # "Ch 1" = our channel screen, not the mixer label
        return
    if text.startswith(EXT_LABEL):     # the iCON has already reconnected behind us: too late, check_extended reports it
        return
    now = time.time()
    if now - drop["ours"] < 4 or now - drop["last"] < DROP_AWAY + 10 or (stats.get("away_until") or 0) > now:
        return
    drop["last"] = now
    log("--", b"", f"888 redrew our mixer label (\"{text.strip()}\") without us: the iCON probably dropped off. "
                   f"Off the 888 for {DROP_AWAY} s so it reconnects first on 1-8")
    threading.Thread(target=go_away, args=(DROP_AWAY, "drop"), daemon=True).start()


def check_extended():
    """If the iCON connects while the Zero is connected (e.g. an iCON power cycle), the 888 makes it the extension of
    the Zero: our label reads "Ch1-16" and the iCON is stuck on 9-16 with only L/R buses, even in Individual mode.
    The 888 decides this when the iCON connects: stepping aside for 6 s or 20 s afterwards didn't help (the iCON went
    to 1-8, then back to 9-16 when we returned). Only an iCON (re)connect while we're away fixes it (2026-12-08). So we
    just report it (stats "extended"); POST /away keeps us off the 888 while the user power-cycles the iCON."""
    label = (stats.get("lcd") or "")[56:56 + 7].strip()
    if label.startswith("Ch1-") or label.startswith("Ch "):
        ext = label.startswith(EXT_LABEL)
        if ext and not stats.get("extended"):
            log("--", b"", "888 joined the iCON to us as channels 9-16 (\"Ch1-16\"): iCON needs a power cycle "
                           "while the Zero is away (POST /away)")
        stats["extended"] = ext


def go_away(secs, why="fix"):
    """Disconnect from the 888 until POST /back or secs seconds. The iCON must be power-cycled meanwhile: if it merely
    falls back to 1-8 while we're gone, the 888 still puts it on 9-16 when we return (2026-12-09 09:31)."""
    try:
        udc = open(GADGET).read().strip() or os.listdir("/sys/class/udc")[0]
        away["until"] = time.time() + secs; stats["away_until"] = away["until"]; stats["away_why"] = why
        with open(GADGET, "w") as f: f.write("\n")
        set_serial()
        log("--", b"", f"off the 888 for {secs} s so the iCON can reconnect first")
        away["back"].clear(); away["back"].wait(secs)
        with open(GADGET, "w") as f: f.write(udc + "\n")
        lcd[56:63] = list(" " * 7); stats["lcd"] = "".join(lcd)   # old "Ch1-16" isn't news: wait for the 888's
        stats["away_until"] = None; stats["extended"] = False
        log("--", b"", "back on the 888")
    except OSError as e:
        log("!!", b"", f"away failed: {e}")


USB_SERIAL = "EQ8-ZERO-01"    # our own USB serial (icon-gadget.sh had the real iCON's "2009-10-30"; see set_serial)


def set_serial():
    """Use our own USB serial, not the real iCON's: with both on the 888 under one identity the 888 kept joining them
    into one 16-channel surface (iCON stuck on 9-16, even in Individual mode); with its own serial it keeps them apart
    (2026-12-08). Set here, while unplugged, because the gadget script is on the read-only root."""
    try:
        f = os.path.join(os.path.dirname(GADGET), "strings/0x409/serialnumber")
        if open(f).read().strip() != USB_SERIAL:
            with open(f, "w") as fh: fh.write(USB_SERIAL + "\n")
            log("--", b"", f"USB serial set to {USB_SERIAL}")
    except OSError as e:
        log("!!", b"", f"couldn't set the USB serial: {e}")


def replug_gadget(gap=1.5):
    """Unplug and replug the gadget so the recorder runs its connect sequence (handshake, names, display) while the
    logger is listening. At power-up the Zero W enumerates about a minute before the logger starts, so the recorder's
    device query went unanswered and it never greeted the Zero until a re-plug (2026-12-08)."""
    try:
        udc = open(GADGET).read().strip() or os.listdir("/sys/class/udc")[0]
        with open(GADGET, "w") as f: f.write("\n")
        set_serial()
        time.sleep(gap)
        with open(GADGET, "w") as f: f.write(udc + "\n")
        log("--", b"", f"re-plugged the gadget ({udc}) so the recorder reconnects")
    except OSError as e:
        log("!!", b"", f"gadget re-plug failed: {e}")


def reader(ping, handshake=True):
    global dev_fd
    state = {}
    first = True
    while True:
        path = find_device()
        if not path:
            stats["device"] = None
            time.sleep(1); continue
        try:
            dev_fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
        except OSError as e:
            log("!!", b"", f"open {path} failed: {e}"); time.sleep(2); continue
        stats["device"] = path
        log("--", b"", f"opened {path}")
        if first:                                  # once per start: make the recorder greet us now that we listen
            first = False
            os.close(dev_fd); dev_fd = None
            replug_gadget(); time.sleep(1.5); continue
        p = Parser()
        try:
            while True:
                r, _, _ = select.select([dev_fd], [], [], 1.0)
                if not r:
                    continue
                chunk = os.read(dev_fd, 1024)
                if not chunk:
                    time.sleep(0.05); continue
                for b in chunk:
                    for msg in p.feed(b):
                        stats["in_msgs"] += 1
                        stats["last_in"] = time.time()
                        note = describe(msg, state)
                        log("<-", msg, note)
                        was = (stats.get("lcd") or "")[56:63]
                        track(msg)
                        if len(msg) > 8 and msg[:6] == [0xF0, 0x00, 0x00, 0x66, 0x14, 0x12]:
                            if (stats.get("lcd") or "")[56:63] != was:
                                band_fresh["ok"] = False                 # channel number changed
                            elif msg[6] < 112 and msg[6] + len(msg) - 8 > 91:
                                band_fresh["ok"] = True                  # band label area redrawn
                        check_extended()
                        check_drop(msg)
                        snap()
                        if ping and msg == [0x90, 0x00, 0x00]:
                            send([0x90, 0x00, 0x7F])
                            stats["pings"] += 1
                        reply = mcu_reply(msg) if handshake else None
                        if reply:
                            send(reply)
                            log("->", reply, "MCU handshake reply")
        except OSError as e:
            log("!!", b"", f"device lost: {e}")
        finally:
            try: os.close(dev_fd)
            except OSError: pass
            dev_fd = None
            time.sleep(1)


class API(http.server.BaseHTTPRequestHandler):
    def _reply(self, code, body, ctype="text/plain"):
        b = body.encode() if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype + "; charset=utf-8")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Content-Length", str(len(b)))
        self.end_headers()
        self.wfile.write(b)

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
            if "hold=1" in self.path:                # the page is about to send: stop stepping bands, then report
                with scan["lock"]:
                    scan["page"] = time.time()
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
        if self.path.startswith("/back"):
            away["back"].set()
            return self._reply(200, "ok\n")
        if self.path.startswith("/away"):
            secs = 90
            if "s=" in self.path:
                try: secs = max(10, min(600, int(self.path.split("s=")[1].split("&")[0])))
                except ValueError: pass
            if (stats.get("away_until") or 0) > time.time():
                return self._reply(200, "already away\n")
            threading.Thread(target=go_away, args=(secs,), daemon=True).start()
            return self._reply(200, "ok\n")
        if self.path.startswith("/replug"):
            threading.Thread(target=replug_gadget, daemon=True).start()
            return self._reply(200, "ok\n")
        if self.path.startswith("/send"):
            raw = self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()
            raw, _, note = raw.partition("#")          # "... # text": what the page meant, for the log
            if note.strip():
                log("--", b"", "page: " + note.strip()[:70])
            try:
                # Hex bytes, optionally with W<ms> waits between them ("90 26 7F W30 90 26 00"): a whole band step
                # or knob turn in one request, since each request to the Zero W costs ~0.25 s (2026-12-09).
                scan["page"] = time.time()
                parts, cur = [], []
                for tok in raw.replace(",", " ").split():
                    if tok[0] in "Ww":
                        parts.append(cur); parts.append(min(1000, int(tok[1:]))); cur = []
                    else:
                        cur.append(int(tok, 16))
                parts.append(cur)
                if note.strip() and not any(isinstance(x, list) and x for x in parts):
                    return self._reply(200, "ok\n")       # a note alone
                if not any(isinstance(x, list) and x for x in parts) or any(
                        isinstance(x, list) and any(not 0 <= b <= 255 for b in x) for x in parts):
                    raise ValueError("bytes 00-FF")
                for x in parts:
                    if isinstance(x, int):
                        time.sleep(x / 1000)
                    elif x:
                        send(x); log("->", x, "sent via /send")
                scan["page"] = time.time()
                return self._reply(200, "ok\n")
            except Exception as e:
                return self._reply(400, f"error: {e}\n")
        self._reply(404, "not found\n")

    def log_message(self, *a):
        pass


def main():
    global logf
    ap = argparse.ArgumentParser()
    # Off by default: in Mackie Control "90 00 xx" is strip 1's Rec/Arm, not a HUI ping. Answering the 888's
    # "Arm 1 light off" (90 00 00) with 90 00 7F pressed Arm 1 (2026-12-08).
    ap.add_argument("--no-scan", action="store_true", help="don't cycle the EQ bands (the page then does it)")
    ap.add_argument("--ping", action="store_true", help="answer HUI pings (90 00 00 -> 90 00 7F); HUI only")
    ap.add_argument("--no-handshake", action="store_true", help="don't answer the Mackie Control handshake")
    ap.add_argument("--port", type=int, default=8888)
    a = ap.parse_args()
    os.makedirs(LOGDIR, exist_ok=True)
    # The Zero has no clock and a read-only root, so every boot starts at the same time: add the boot id.
    boot = open("/proc/sys/kernel/random/boot_id").read()[:8]
    logf = open(os.path.join(LOGDIR, time.strftime("midi-%Y%m%d-%H%M%S-") + boot + ".log"), "a")
    log("--", b"", f"eqlogger start, ping reply {'on' if a.ping else 'off'}, "
                   f"MCU handshake {'off' if a.no_handshake else 'on'}")
    threading.Thread(target=reader, args=(a.ping, not a.no_handshake), daemon=True).start()
    scan["on"] = not a.no_scan; stats["zscan"] = scan["on"]
    threading.Thread(target=scanner, daemon=True).start()
    http.server.ThreadingHTTPServer(("0.0.0.0", a.port), API).serve_forever()


if __name__ == "__main__":
    main()
