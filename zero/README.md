# 888 EQ box on a Raspberry Pi Zero

The Pi Zero does the same job as the ESP32 version (`../esp32`): to the 888 it looks like a second iCON
Platform M+, and it serves the EQ page at **http://eq8.local:8888/**. The ESP32 is simpler (one firmware file,
its own hotspot, ready in about a second). The Pi joins an existing Wi-Fi network and is easier to change.

Tested with a **Pi Zero W** on an 888. A Pi Zero 2 W should work the same.

## What's here
| File | Job |
|---|---|
| `icon-gadget.sh`, `icon-gadget.service` | USB identity: the Zero's data port appears as an iCON (own serial `EQ8-ZERO-01`) |
| `eqlogger.py`, `eqlogger.service` | Talks Mackie Control with the 888, keeps the display, steps the EQ bands, serves the page and an HTTP API on port 8888, logs everything |
| `web/eq.html` | The EQ page |
| `install.sh` | Installs all of the above on the Zero |
| `readonly.sh` | Read-only root, so pulling the power is safe |
| `wifi-keyfile.sh` | Repairs a Wi-Fi setting that Pi OS rewrites at boot (install.sh does this already) |
| `passthru.py`, `install-pass.sh`, `eq8-passthru.service` | Optional capture box: a Pi 4 between the 888 and the real iCON, logging both ways. Only for working out the protocol |

## 1. Prepare the card
1. **Raspberry Pi Imager**: your Zero model, **Raspberry Pi OS Lite** (32-bit for a Zero W, 64-bit for a Zero 2 W).
2. Edit settings:
   - Hostname `eq8`, a username of your choice.
   - Wi-Fi: the network the tablet will use. The Zero has 2.4 GHz Wi-Fi only.
   - Services: enable SSH.
3. Write the card and put it in the Zero.

## 2. Install
Power the Zero from any USB charger and wait about 2 minutes. Then, from this folder on your computer:
```
scp -r icon-gadget.sh icon-gadget.service eqlogger.py eqlogger.service install.sh readonly.sh web <user>@eq8.local:~/
ssh -t <user>@eq8.local 'sudo bash ~/install.sh && sudo bash ~/readonly.sh on && sudo reboot'
```
The program, page and logs live in `/boot/firmware/eq8/` (still writable with the read-only root).

## 3. Connect it to the 888
```
888  [USB-A] ── USB hub ──┬── iCON Platform M+
                          └── Pi Zero data port (micro-USB marked USB, not PWR)
```
- On the 888: **Controllers > Multiple Controllers = Individual**.
- Any USB hub will do; it doesn't need its own power. The 888's USB-A port powers the Zero. Power the iCON from its
  own supply, not from the hub.
- **Order matters:** the iCON should connect while the Zero is off the 888 (or both at 888 start-up). If the iCON
  connects while the Zero is already on, the 888 puts the iCON on channels 9-16. The Zero watches for the iCON
  dropping off and steps aside for 45 s so it reconnects on 1-8; if it still lands on 9-16, the page shows a fix button.

## 4. Use it
On the tablet (same Wi-Fi): **http://eq8.local:8888/**, then **Go live**. If `.local` names don't work on your
network, use the Zero's IP address from the router.

## HTTP API (port 8888)
| | |
|---|---|
| `GET /status` | what the 888 shows the Zero (display text, SEL/Solo LEDs, each band's last reading), link state |
| `GET /log?n=200` | recent messages |
| `POST /send` | hex MIDI bytes, with optional `W<ms>` waits, e.g. `90 26 7F W250 90 26 00` (band button) |
| `POST /replug` | re-plug the USB gadget so the 888 reconnects |
| `POST /away?s=90`, `POST /back` | step off the 888 for a while, and come back |

Full logs: `/boot/firmware/eq8/logs/` (readable on a computer from the SD card's boot partition).

## Updating
```
cat eqlogger.py | ssh <user>@eq8.local 'sudo tee /boot/firmware/eq8/eqlogger.py >/dev/null'
cat web/eq.html | ssh <user>@eq8.local 'sudo tee /boot/firmware/eq8/eq.html >/dev/null'
ssh <user>@eq8.local 'sync && sudo systemctl restart eqlogger'
```

## Undo
`sudo bash readonly.sh off && sudo reboot`, then `sudo systemctl disable --now eqlogger icon-gadget` and remove the
`dtoverlay=dwc2,dr_mode=peripheral` line from `/boot/firmware/config.txt`.
