# 8-Series EQ box on an ESP32-S3

The ESP32-S3 does the Pi Zero's job (`../zero/eqlogger.py`) on a small board. To the 888 it looks like a second
iCON Platform M+. It makes its own Wi-Fi hotspot and serves the EQ page. It starts in about a second, and it's safe
to unplug at any time.

**Status:** working on an 888 (iCON Platform M+ on channels 1-8, the box alongside it).

## What you need
- An **ESP32-S3** board with two USB-C ports, marked **COM** (or UART) and **USB**, for example an
  "ESP32-S3 DevKitC-1 N16R8" or a "YD-ESP32-S3". It must be an **S3** (or S2). A plain ESP32, C3 or C6 can't act as
  a USB device.
- **Leave the USB-OTG pads on the back unbridged.** (The [788T Remote](https://github.com/katfish61/788t-remote)
  board has them bridged.) Here the 888
  powers the board through its **USB** port, and bridged pads would join that 5 V supply to the COM port's.
- A USB-C to USB-A data cable to the 888's hub (the same hub as the iCON).

A 788T Remote board, with its pads bridged, also works for trying it out. On the 888, the hub's 5 V then powers the
board through the bridge, which is fine **as long as nothing is in the COM port**. To put it back as a 788T Remote,
flash the 788T Remote's `esp32/firmware/788t-bridge-esp32.bin` at `0x0` the same way.

## 1. Put the firmware on the board
No software to install; you need Chrome or Edge on a computer.

1. Use [`firmware/eq8-esp32.bin`](firmware/eq8-esp32.bin).
2. Plug the board's **COM** port into the computer. Nothing should be in the board's USB port.
3. Open Espressif's web flasher: https://espressif.github.io/esptool-js/
4. Set the baud rate to 460800, click **Connect**, and pick the board's serial port.
5. Set **Flash Address** to `0x0`, choose the file, and click **Program**.
6. When it reaches 100 %, unplug the board.

If Connect doesn't find the board, hold its **BOOT** button while plugging it in, then try again.

## 2. Connect it to the 888
```
888  [USB-A] ── USB hub ──┬── iCON Platform M+
                          └── [USB]  ESP32-S3      (data and power from the 888)
```
- Any USB hub will do; it doesn't need its own power. The 888's USB-A port powers the board, and the iCON runs on
  its own supply.
- On the 888: **Controllers > Multiple Controllers = Individual**.
- Nothing in the board's COM port while it's on the 888.
- If the iCON and the board are both plugged in when the 888 starts, that's fine. If the iCON is power-cycled or
  re-plugged later, the board steps off the 888 for 45 s so the iCON gets channels 1-8 (the page says so).

## 3. Use it
1. Join the Wi-Fi **888 EQ** (password `888eqremote`).
2. Open **http://10.42.0.1/** and press **Go live**.

`http://10.42.0.1/status` shows what the 888 sends the board; `http://10.42.0.1/log` lists recent messages and
`http://10.42.0.1/log?ev=1` only the events (start, Wi-Fi, USB, channel changes, what the page sent), going back further.
A hotspot without internet: some phones and tablets offer to leave it, or send traffic over mobile data instead.
Choose to stay connected (Android: "Keep Wi-Fi connection"; iPhone/iPad: join it and don't tap "Use Other Network").

## Spectrum analyser (optional)
The page can draw the 888's sound behind the EQ curve, about 10 times a second. The box needs an audio feed from an
888 output, in one of two ways. It finds which one is fitted by itself (and checks again every few seconds), so the
same firmware file works with either, or with neither: then the page shows "spectrum: no audio input".

**Option A: the ESP32's own ADC.** Five parts and a 3.5 mm socket, in a small inline box on a thin cable, or in a
second case stacked under the board's. About 50-60 dB of range, which is plenty for a display.
```
3.5 mm tip (L)    ──[47k]──┐
3.5 mm ring (R)   ──[47k]──┴──┤├── 1 µF ──┬── GPIO 1
                                          ├──[100k]── 3V3
3.5 mm sleeve     ── GND                  └──[100k]── GND
```
The two 47k resistors mix left and right, and leave room for the 888's hottest output level; the two 100k hold
GPIO 1 at half the supply; the 1 µF passes the audio and keeps the 888's output and the ESP32 apart for DC.

| Part | Qty | Notes |
|---|---|---|
| 47 kΩ resistor | 2 | Any wattage (they carry under 1 mW); 1/8 W keeps it small |
| 100 kΩ resistor | 2 | Same |
| 1 µF ceramic capacitor | 1 | Marked "105", 10 V or more. Ceramic is a few mm across and has no + or -; an electrolytic works (+ toward GPIO 1) but is bulkier |
| 3.5 mm stereo socket | 1 | PCB-mount or cable-mount |
| Small box | 1 | e.g. Hammond 1551 size (about 35 × 35 × 20 mm), or a lump of 12-19 mm heat-shrink |
| Stripboard | 1 | A stamp-sized piece |
| 2-core shielded cable | short | Mic cable: two cores plus a screen. Just long enough to reach the ESP32 |
| 3.5 mm stereo cable | 1 | Any ordinary one, from X5/X6 to the box |

**Building it:**
```
X5/X6 ─ 3.5 mm cable ─► inline box                                  2-core shielded       ESP32
                        tip  (L) ──[47k]──┐
                        ring (R) ──[47k]──┴──┤├ 1 µF ──┬─────────── core 1 ──────────── GPIO 1
                                                       ├──[100k]─── core 2 ──────────── 3V3
                                                       └──[100k]──┐
                        sleeve ───────────────────────────────────┴─ screen ─────────── GND
```

1. Drill the box: one hole for the socket (or a slot if it's PCB-mount), one just big enough for the cable. Drill a
   small hole in the ESP32's case for the other end. Thread the cable through both before soldering.
2. **Stripboard:** socket tip → 47k, socket ring → 47k, both 47k to one strip (the mix). Mix strip → 1 µF → a
   second strip (the GPIO 1 line). From the GPIO 1 line: one 100k to a 3V3 strip, one 100k to a GND strip. Socket
   sleeve to the GND strip.
3. **Cable at the box:** core 1 to the GPIO 1 line, core 2 to the 3V3 strip, the screen to the GND strip. Tie a
   knot in the cable inside the box so a tug pulls on the box, not the joints.
4. **Cable at the ESP32:** core 1 to GPIO 1, core 2 to 3V3, the screen to GND. Knot it inside the case too.
   Heat-shrink every joint.
5. **Check with a meter** before connecting the 888: socket tip to ring about 94k; tip or ring to sleeve, no
   connection. With the board powered, GPIO 1 reads about 1.65 V.
6. Plug an ordinary 3.5 mm cable from X5/X6 into the box and turn on **Spectrum** on the page: it shows a live
   display within about 5 seconds.

**Or stacked:** a second case like the board's, fixed underneath it, holds the stripboard and the socket, with short
wires up into the board's case. It makes one solid unit with no cable to snag.
- **Wiring:** the same as above, with three short wires in place of the shielded cable: the GPIO 1 line to GPIO 1,
  the 3V3 strip to 3V3, the GND strip to GND. Twist them together; over this short distance they need no screen (if
  you use shielded cable anyway, the screen goes to GND at both ends).
- **Socket opening:** big enough for the plug's body, not just its 3.5 mm barrel. Many cable plugs have a moulding
  that needs about 6-8 mm of room around the barrel to go all the way in, and a plug that isn't fully home can short
  the tip or ring to the sleeve. Try a few cables.
- **Fix the socket firmly** (its nut, or glue for a PCB-mount one), so pushing a plug in doesn't strain the joints.
- **Leave room for the USB-C plugs:** the lower case must not catch a plug's moulding in the board's COM and USB
  ports.
- Do the same **meter checks** (step 5) before connecting the 888.

**Option B: a PCM1808 board** (about £3): 24-bit, 90+ dB of range, a cleaner picture of quiet sounds. Look for a
module with FMT, MD0 and MD1 pins (or pads), and ideally a 3.5 mm input socket.

| PCM1808 | ESP32-S3 |
|---|---|
| SCK (SCKI) | GPIO 4 |
| BCK | GPIO 5 |
| LRC (LRCK) | GPIO 6 |
| OUT (DOUT) | GPIO 7 |
| FMT, MD0, MD1 | GND (I2S format, slave mode) |
| 3.3V, 5V, GND | 3V3, 5V, GND |

Either way:
- **Audio in: the 888's X5/X6 output** (the 3.5 mm stereo line output) is the best feed. It needs no splitter, the
  headphone level doesn't change the picture, and the cable plugs straight in. In the 888's output routing, set the
  jack to output and send it what you want to see (the L/R mix, a bus, or a channel). Its full level (+6 dBu) fits
  the ADC circuit; a PCM1808 only clips in the top 4 dB, which normal levels never reach.
- **Or X7/X8** (the 3.5 mm headphone-style jack: tip X7, ring X8), if X5/X6 is in use and you listen on the 1/4"
  jack. Route the L/R mix or a bus to it so the headphone knob doesn't change the picture. It goes up to +14 dBu,
  8 dB hotter than X5/X6: with the ADC circuit, peaks above about -8 dBFS flatten the top of the display (harmless;
  use 270k instead of the 47k to fit its full level, at the cost of 9 dB on X5/X6). A PCM1808 clips above about
  -12 dBFS here, so it's better on X5/X6.
- **Or the headphone output** through a 3.5 mm Y-splitter, as a last resort. The spectrum then follows the
  headphone level and whatever you solo; start low and turn up until it fills the graph.
- The 888's USB-C audio can't be used: it needs a USB host (a computer), and the board's only USB connection is
  already the 888's controller. The TA3 outputs work too, but need a TA3 plug and are hotter than needed.
- **What you see** is whatever that output carries, after the EQ, so EQ changes show straight away. Solo (PFL) a
  channel on the 888 to see it on its own, or send a bus to a spare output.
- **Wi-Fi power:** the hotspot transmits at 8 dBm, not the usual 20. At full power each Wi-Fi burst dipped the
  board's supply and showed on the ADC input as a block of noise below about 500 Hz that no 888 filter could remove
  (it gets in after the 888). 8 dBm still reaches a tablet across a room; if yours drops the hotspot at your working
  distance, raise "Wi-Fi transmit power" in menuconfig.
- Pins, and forcing one input, are in menuconfig ("888 EQ box"); the analyser can be turned off there too.
- `http://10.42.0.1/spectrum` gives the raw numbers: the input in use (`src`), and 120 bands from 20 Hz to 20 kHz in
  dBFS + 120, as hex.
- The **Spectrum** button on the page turns the display on and off. In demo mode it shows a simulated voice.

## Differences from the Zero
- Its own 2.4 GHz hotspot (up to 4 devices) at 10.42.0.1, at low power (8 dBm: across a room, not a building).
- USB serial `EQ8-ESP-01` (the Zero is `EQ8-ZERO-01`; the real iCON's is different again). Two controllers with the
  same serial made the 888 put the iCON on 9-16.
- The log is kept in memory (the last 300 lines), not on a card.
- Page updates mean flashing a new firmware file.

## Building from source
Needs ESP-IDF 5.5 (installed at `~/esp/esp-idf` on the Mac this was built on). The build embeds
`../zero/web/eq.html`, so a page change is picked up on the next build.
```
cd esp32
. ~/esp/esp-idf/export.sh
idf.py set-target esp32s3      # first time
idf.py menuconfig              # optional: "888 EQ box" → hotspot name, password, channel; join a home Wi-Fi
idf.py build
idf.py merge-bin -o "$PWD/firmware/eq8-esp32.bin"
idf.py -p /dev/cu.usbserial-* flash monitor     # or flash over COM directly
```
To test at home, set "Also join this Wi-Fi" in menuconfig: the board then also appears on that network as
`eq8esp`, and its address is in the log.
