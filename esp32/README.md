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
888  [USB-A] ── powered hub ──┬── iCON Platform M+
                              └── [USB]  ESP32-S3      (data and power from the 888)
```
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
With a **PCM1808** ADC board (about £3) the page draws the 888's sound behind the EQ curve, about 10 times a second.
Without it everything else works the same, and the page shows "spectrum: no audio board".

| PCM1808 | ESP32-S3 |
|---|---|
| SCK (SCKI) | GPIO 4 |
| BCK | GPIO 5 |
| LRC (LRCK) | GPIO 6 |
| OUT (DOUT) | GPIO 7 |
| FMT, MD0, MD1 | GND (I2S format, slave mode) |
| 3.3V, 5V, GND | 3V3, 5V, GND |

- **Audio in:** an 888 output to the board's L and R inputs, for example the headphone output with a 3.5 mm cable.
  The board clips at about 1 V RMS, so start with the headphone level low.
- **What you see** is whatever that output carries, after the EQ, so EQ changes show straight away. Solo (PFL) a
  channel on the 888 to see it on its own, or send a bus to a spare output.
- The pins can be changed in menuconfig ("888 EQ box"), and the analyser can be turned off there.
- `http://10.42.0.1/spectrum` gives the raw numbers: 120 bands from 20 Hz to 20 kHz, in dBFS + 120, as hex.
- The **Spectrum** button on the page turns the display on and off. In demo mode it shows a simulated voice.

## Differences from the Zero
- Its own 2.4 GHz hotspot (up to 4 devices) at 10.42.0.1.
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
