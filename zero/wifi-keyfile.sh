#!/bin/bash
# Run ON THE ZERO as root (nohup: the Wi-Fi drops for a moment). Replaces the netplan Wi-Fi connection, which Pi OS
# rewrites at every boot (found empty after power pulls), with a NetworkManager keyfile that is only written on change.
set -e
OLD=$(nmcli -t -f NAME,TYPE connection show | awk -F: '$2=="802-11-wireless" && $1 ~ /^netplan-/{print $1; exit}')
[ -n "$OLD" ] || { echo "no netplan Wi-Fi connection; nothing to do"; nmcli -t -f NAME,FILENAME connection show; exit 0; }
SSID=$(nmcli -g 802-11-wireless.ssid connection show "$OLD")
PSK=$(nmcli -s -g 802-11-wireless-security.psk connection show "$OLD")
cat > /etc/NetworkManager/system-connections/home.nmconnection <<KF
[connection]
id=home
type=wifi
interface-name=wlan0
autoconnect=true

[wifi]
mode=infrastructure
ssid=$SSID

[wifi-security]
key-mgmt=wpa-psk
psk=$PSK

[ipv4]
method=auto

[ipv6]
method=auto
KF
chmod 600 /etc/NetworkManager/system-connections/home.nmconnection
mkdir -p /root/netplan-backup && cp -a /etc/netplan/. /root/netplan-backup/
rm -f /etc/netplan/90-NM-*.yaml /etc/netplan/50-cloud-init.yaml
mkdir -p /etc/cloud/cloud.cfg.d && echo 'network: {config: disabled}' > /etc/cloud/cloud.cfg.d/99-eq8-no-network-config.cfg
sync
nmcli connection reload
nmcli -t -f NAME,TYPE,FILENAME connection show
echo "Wi-Fi now: home.nmconnection (ssid $SSID). Rebooting to check."
sync; sleep 2; reboot
