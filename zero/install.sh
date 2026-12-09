#!/bin/bash
# Run ON THE ZERO after first boot (see README.md):  sudo bash install.sh
# Installs the iCON gadget + logger, turns on USB device mode, and moves the Wi-Fi settings to a NetworkManager
# keyfile. Afterwards run readonly.sh on to make the root filesystem read-only (safe to unplug).
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
cd "$(dirname "$0")"

install -m 755 icon-gadget.sh /usr/local/bin/icon-gadget.sh
install -m 644 icon-gadget.service eqlogger.service /etc/systemd/system/
[ -f eq8-selftest.service ] && install -m 644 eq8-selftest.service /etc/systemd/system/   # development only

# Program, test script and logs on the boot partition (stays writable with a read-only root; readable on a Mac).
mkdir -p /boot/firmware/eq8/logs
install -m 644 eqlogger.py /boot/firmware/eq8/
[ -f selftest.sh ] && install -m 644 selftest.sh /boot/firmware/eq8/
# The EQ page, served by the logger / pass-through at http://<pi>:8888/ (copied flat or from web/).
for f in eq.html web/eq.html; do [ -f "$f" ] && install -m 644 "$f" /boot/firmware/eq8/eq.html && break; done
rm -f /usr/local/bin/eqlogger.py

# USB device (peripheral) mode on the Zero's data port.
# Look for our exact line: Trixie images already carry "dtoverlay=dwc2,dr_mode=host" under [cm5].
CFG=/boot/firmware/config.txt
grep -q '^dtoverlay=dwc2,dr_mode=peripheral' "$CFG" || printf '\n[all]\ndtoverlay=dwc2,dr_mode=peripheral\n' >> "$CFG"
grep -q '^dwc2' /etc/modules || echo dwc2 >> /etc/modules
grep -q '^libcomposite' /etc/modules || echo libcomposite >> /etc/modules

# Wi-Fi: Pi OS Trixie keeps the Imager's Wi-Fi as netplan files, which were found empty (0 bytes) after power
# pulls on 2026-12-07. Move each Wi-Fi connection to a NetworkManager keyfile and stop cloud-init rewriting it.
for c in $(nmcli -t -f NAME,TYPE connection show | awk -F: '$2=="802-11-wireless"{print $1}'); do
  f=$(nmcli -g connection.filename connection show "$c" 2>/dev/null || true)
  case "$f" in
    /etc/NetworkManager/system-connections/*) echo "Wi-Fi '$c' already a keyfile" ;;
    *) nmcli connection migrate --plugin keyfile "$c" && echo "Wi-Fi '$c' moved to a keyfile" ;;
  esac
done
mkdir -p /etc/cloud/cloud.cfg.d
echo 'network: {config: disabled}' > /etc/cloud/cloud.cfg.d/99-eq8-no-network-config.cfg
ls -la /etc/netplan /etc/NetworkManager/system-connections

systemctl daemon-reload
systemctl enable icon-gadget.service eqlogger.service
[ -f /etc/systemd/system/eq8-selftest.service ] && systemctl enable eq8-selftest.service

echo "Done. Reboot now: sudo reboot"
