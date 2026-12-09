#!/bin/bash
# Make the Pi Zero 2 W appear over USB as an iCON Platform M+ (USB MIDI, one port in, one out).
# Identity copied from the real iCON on 2026-12-02.
# Run as root at boot (icon-gadget.service). Safe to run again: it tears down an old gadget first.
set -e

G=/sys/kernel/config/usb_gadget/icon
modprobe libcomposite
mountpoint -q /sys/kernel/config || mount -t configfs none /sys/kernel/config

# Tear down an existing gadget so the script can be re-run.
if [ -d "$G" ]; then
  echo "" > "$G/UDC" 2>/dev/null || true
  rm -f "$G"/configs/c.1/midi.usb0
  rmdir "$G"/configs/c.1/strings/0x409 "$G"/configs/c.1 "$G"/functions/midi.usb0 "$G"/strings/0x409 "$G" 2>/dev/null || true
fi

mkdir -p "$G"
cd "$G"
echo 0x1d03 > idVendor        # iCON
echo 0x011c > idProduct       # Platform M+
echo 0x0100 > bcdDevice
echo 0x0110 > bcdUSB          # the iCON reports USB 1.1 (the kernel rewrites this to 0x0200 when binding)
echo full-speed > max_speed   # the iCON is a full-speed device; without this the Zero comes up high-speed
echo 0x00   > bDeviceClass    # class per interface, like the iCON

mkdir -p strings/0x409
echo "iCON"              > strings/0x409/manufacturer
echo "Platform M+ V2.19" > strings/0x409/product
# Our own serial, not the real iCON's "2009-10-30": with both on the 888 under one identity, the 888 kept joining
# them into one 16-channel surface (iCON stuck on 9-16, even in Individual mode). With its own serial the 888 keeps
# them apart (2026-12-08).
echo "EQ8-ZERO-01"       > strings/0x409/serialnumber

mkdir -p functions/midi.usb0
echo 1        > functions/midi.usb0/in_ports
echo 1        > functions/midi.usb0/out_ports
echo eqgadget > functions/midi.usb0/id      # ALSA card id on the Zero, used by the logger to find it

mkdir -p configs/c.1/strings/0x409
echo "MIDI" > configs/c.1/strings/0x409/configuration
echo 250    > configs/c.1/MaxPower           # mA; the powered hub supplies it
ln -s functions/midi.usb0 configs/c.1/

ls /sys/class/udc | head -n1 > UDC
echo "iCON gadget up on $(cat UDC)"
