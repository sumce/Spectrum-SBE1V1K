#!/bin/bash
set -eu
. ../../environment
dest=${1:?new root or empty initial stage}
[ -d "$dest" ] || mkdir -p "$dest"
[ ! -e "$dest/bin/busybox" ] || { echo 'select empty staging area'; exit 2; }
cp -a userland/. "$dest/"
bash board/apply.sh "$dest"
cp -a radio/root/. "$dest/"
cp -a scripts/. "$dest/"
# No automatic kmod scanning of these radios or dedicated accelerators.
[ -f "$dest/etc/ath12k.manual-load" ]
[ ! -e "$dest/etc/modules.d/ath12k" ]
[ -x "$dest/init" ]
[ -x "$dest/etc/init.d/sbe1v1k" ]
[ -x "$dest/usr/sbin/sbe1v1k-caldata" ]
[ -x "$dest/usr/sbin/sbe1v1k-wifi" ]
[ -L "$dest/var" ]
cmp "$dest/lib/firmware/ath12k/QCN9274/hw2.0/board-2.bin" radio/root/lib/firmware/ath12k/QCN9274/hw2.0/board-2.bin
grep -q 'qualcommbe/ipq95xx' "$dest/etc/openwrt_release"
find "$dest" -type f -name '*.ko' |grep . && { echo "unexpected kernel modules before final staging"; exit 1; } || true
