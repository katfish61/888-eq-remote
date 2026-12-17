# 888 EQ Remote

A touch-screen EQ for the **Sound Devices 888**, in a browser on a phone or tablet. Pick a channel and drag the
low-cut and the three EQ bands on a curve, or tap in values. Changes go to the 888 in under a second, and changes
made on the 888 or on an iCON show up on the page.

![The EQ page on an iPad: channel 3, a low-mid dip, a presence lift and a high shelf, with the low-cut at 100 Hz](docs/eq-lav.png)

It works through a small box on the 888's USB port that the 888 takes for a second **iCON Platform M+** controller:

- **ESP32-S3 board** ([`esp32/`](esp32/)): about £10, powered by the 888, makes its own Wi-Fi hotspot. Flash one
  file from a browser; nothing to install. **Recommended.**
- **Raspberry Pi Zero** ([`zero/`](zero/)): joins an existing Wi-Fi network; easier to change.

The page itself is [`zero/web/eq.html`](zero/web/eq.html); both boxes serve it.

[![Donate with PayPal](https://img.shields.io/badge/Donate-PayPal-0070ba?logo=paypal&logoColor=white)](https://paypal.me/keithtunney)

If it saves you time on set and you'd like to say thanks, contributions are welcome through
[PayPal](https://paypal.me/keithtunney).

> Not a Sound Devices or iCON product, and not affiliated with either. Free to use, at your own risk. Try it on a
> test setup before a job, use it between takes with care, and keep the 888's own controls in reach.

## What it does
- **Per channel:** EQ off / on, low-cut frequency and on/off, low, mid and high bands with gain, frequency and Q,
  shelf or peak for the low and high bands, and band bypass.
- **Reads from the 888:** the page reads each channel's EQ off the 888's display, so it starts from what's set.
- **Follows the iCON:** a channel chosen on the iCON opens on the page, and EQ changes made on the iCON or the 888
  appear there.
- Shows the channel's name and trim.
- **Spectrum analyser** (ESP32, optional): the channel's sound drawn behind the EQ curve, from an 888 output through
  five parts in a small box (inline, or stacked under the board) or a £3 PCM1808 board. See [`esp32/README.md`](esp32/README.md#spectrum-analyser-optional).

![A narrow mid-band notch at 2 kHz on channel 5](docs/eq-notch.png)

<sub>Screenshots from the page's demo mode, which runs without a box: open `zero/web/eq.html` in a browser.</sub>

**In use:** music through an 888 channel, the EQ moved on the iPad, with the 888 and an iCON following and the
spectrum drawn behind the curve. Sound recorded from the 888's output.

[![Video: the EQ page on an iPad changing an 888 channel's EQ while music plays (85 s, with sound)](docs/eq-demo.jpg)](docs/eq-demo.mp4)

## What it can't do
- **Pre / Post EQ:** the 888 doesn't show or accept Pre vs Post from a controller. Set it on the 888 (the page
  has a note of it). Off / on works.
- **Its own controller slot:** the 888 needs **Controllers > Multiple Controllers = Individual**, so the box and an
  iCON each have their own channel screen.
- **Plug-in order:** if an iCON connects while the box is already on the 888, the 888 joins them and puts the iCON on
  channels 9-16. The box watches for the iCON reconnecting and steps aside for 45 s so the iCON gets 1-8; if it
  still lands on 9-16, the page shows a fix button.
- **32-bit float:** in this mode the 888 records ISO tracks without EQ (the 888's behaviour, not the page's).
- Only tested on an **888**. The model menu has the Scorpio and 833, untested.

## Quick start (ESP32)
1. Get an **ESP32-S3** board with two USB-C ports (COM and USB), e.g. an ESP32-S3 DevKitC-1 or YD-ESP32-S3.
2. Flash [`esp32/firmware/eq8-esp32.bin`](esp32/firmware/eq8-esp32.bin) at address `0x0` with Espressif's web
   flasher (details in [`esp32/README.md`](esp32/README.md)).
3. On the 888, set **Multiple Controllers = Individual**, and plug the board's **USB** port into a USB hub on the
   888's USB-A port (with an iCON too, if you have one). The hub doesn't need its own power supply.
4. On the tablet, join the Wi-Fi **888 EQ** (password `888eqremote`; change it when building from source), open
   **http://10.42.0.1/** and tap **Go live**.

## How it works
The 888 supports the iCON Platform M+ over **Mackie Control**. The box presents the same USB identity (with its
own serial number, so the 888 keeps it apart from a real iCON), answers the Mackie Control handshake, and then:
- **reads** the 888's channel screen text (the EQ values for the selected band), its SEL and Solo lights,
- **sends** button presses (SEL, the EQ band button, EQ off/on) and knob turns (gain, frequency, Q, low-cut),
- **steps** through the low, mid and high bands while idle, so the page always has all three bands' values.

The page does the rest: it works out the knob turns needed to reach a value, checks the 888's display after each
move, and corrects if needed. The 888 ignores very short button presses, so presses are held for 250 ms.

## Related
[788T Remote](https://github.com/katfish61/788t-remote): a touch-screen remote for the Sound Devices 788T.

## License
MIT (see [LICENSE](LICENSE)). Sound Devices, 888, Scorpio and 833 are trademarks of Sound Devices, LLC; iCON and
Platform M+ are trademarks of iCON Pro Audio. Named here only to describe compatibility.
