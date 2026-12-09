#!/bin/bash
# Run ON THE PI 4 (capture box):  sudo bash install-pass.sh
# Same base as the Zero (install.sh: iCON gadget on the USB-C port, keyfile Wi-Fi), but runs the pass-through
# (real iCON on a USB-A port) instead of the logger. Afterwards: sudo bash readonly.sh on && sudo reboot
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
cd "$(dirname "$0")"
bash install.sh
install -m 644 passthru.py /boot/firmware/eq8/
install -m 644 eq8-passthru.service /etc/systemd/system/
systemctl daemon-reload
systemctl disable eqlogger.service
systemctl disable eq8-selftest.service 2>/dev/null || true
systemctl enable eq8-passthru.service
echo "Pass-through installed. Reboot now: sudo reboot"
