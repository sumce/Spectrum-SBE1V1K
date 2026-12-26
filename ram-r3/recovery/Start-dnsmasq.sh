#!/bin/sh
# Use the OneNAS SBE1V1K recovery configuration on a dedicated wired link.
set -eu
cd "$(dirname "$0")"
test "$#" -eq 1 || { echo "Usage: sh Start-dnsmasq.sh WIRED_INTERFACE"; exit 1; }
nic=$1
case "$nic" in
    ""|lo|lo0|*[!a-zA-Z0-9_-]*) echo "Select a wired interface."; exit 1;;
esac
case "$(uname -s)" in
    Darwin)
        if networksetup -listallhardwareports | awk '/Hardware Port:/ {wifi=($0 ~ /Wi-Fi|AirPort/)} /Device:/ && wifi {print $2}' | grep -Fxq "$nic"; then
            echo "Select a wired Ethernet interface."; exit 1
        fi
        ifconfig "$nic" | grep -Eq 'inet 172\.16\.252\.252 netmask 0xffff0000' || {
            echo "Set the Ethernet interface to 172.16.252.252/16 first."; exit 1; }
        dns="$(brew --prefix dnsmasq)/sbin/dnsmasq"
        ;;
    Linux)
        test -d "/sys/class/net/$nic/device" && test ! -d "/sys/class/net/$nic/wireless" &&
            test "$(cat "/sys/class/net/$nic/type")" = 1 || {
            echo "Use a physical Ethernet interface."; exit 1; }
        ip -4 -o addr show dev "$nic" | grep -Fq ' 172.16.252.252/16 ' || {
            echo "Set the Ethernet interface to 172.16.252.252/16 first."; exit 1; }
        dns=$(command -v dnsmasq || printf '%s\n' /usr/sbin/dnsmasq)
        ;;
    *) echo "Use native Linux or macOS."; exit 1 ;;
esac
test -x "$dns" || { echo "Install dnsmasq first."; exit 1; }
if command -v sha256sum >/dev/null 2>&1; then
    grep '  tftp-root/' SHA256SUMS | sha256sum -c -
else
    grep '  tftp-root/' SHA256SUMS | shasum -a 256 -c -
fi
dir=$(mktemp -d /tmp/sbe1v1k.XXXXXXXX)
cleanup() {
    for f in "$dir"/files/* "$dir"/leases "$dir"/pid "$dir"/dnsmasq.conf; do
        if test -f "$f"; then unlink "$f"; fi
    done
    rmdir "$dir/files" "$dir" 2>/dev/null || :
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
mkdir "$dir/files"
cp tftp-root/initramfs.itb tftp-root/rtq7300t_boot_auto_upgrade_fw.img "$dir/files/"
cp dnsmasq.conf "$dir/dnsmasq.conf"
chmod 755 "$dir" "$dir/files"
chmod 644 "$dir"/files/*
set -- --conf-file="$dir/dnsmasq.conf" --interface="$nic" --tftp-root="$dir/files" --pid-file="$dir/pid" --dhcp-leasefile="$dir/leases"
"$dns" --test "$@"
echo "Only PC and SBE1V1K LAN1 on $nic. Stop other DHCP/TFTP services."
echo "Press Ctrl+C to cancel or Enter to start. Stop with Ctrl+C after BOTH files are sent."
read -r answer
sudo "$dns" --keep-in-foreground "$@"
