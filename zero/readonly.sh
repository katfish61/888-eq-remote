#!/bin/bash
# Run ON THE ZERO:  sudo bash readonly.sh on|off|status   (takes effect after a reboot)
# on:  root filesystem becomes a RAM overlay, so pulling the power can't damage it. Changes to the system are lost
#      at each reboot. /boot/firmware stays writable: the logger, selftest.sh and the logs live in /boot/firmware/eq8.
# off: back to a normal writable system (needed for apt, Wi-Fi changes, install.sh). Quick edits without turning it
#      off: sudo mount -o remount,rw /media/root-ro, edit under /media/root-ro, sync, reboot.
set -e
[ "$(id -u)" = 0 ] || { echo "run with sudo"; exit 1; }
case "${1:-status}" in
  on)  raspi-config nonint do_overlayfs 0
       # raspi-config also marks /boot/firmware read-only; keep it writable for the logger and its logs.
       sed -i '/\/boot\/firmware/s/defaults,ro/defaults/' /etc/fstab
       echo "Read-only root ON after reboot: sudo reboot" ;;
  off) raspi-config nonint do_overlayfs 1; echo "Read-only root OFF after reboot: sudo reboot" ;;
  status) if grep -q 'overlayroot' /proc/cmdline || mount | grep -q ' / type overlay'; then echo "read-only (overlay) now"; else echo "writable now"; fi ;;
  *) echo "usage: sudo bash readonly.sh on|off|status"; exit 1 ;;
esac
