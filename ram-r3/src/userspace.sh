#!/bin/bash
# Alternative to the archived, hash-locked pre-overlay root in inputs/.
# Requires an archive of the pinned public snapshot once downloads rotate.
set -euo pipefail
cd "$(dirname "$0")"
. ./env
t=https://downloads.openwrt.org/snapshots/targets/qualcommbe/ipq95xx
mkdir -p ib cache ibcache original
for name in openwrt-imagebuilder-qualcommbe-ipq95xx.Linux-x86_64.tar.zst openwrt-qualcommbe-ipq95xx-askey_sbe1v1k-initramfs-uImage.itb; do
 test -f "$name" || curl -fsSL --retry 3 "$t/$name" -o "$name"
done
sha256sum -c inputs/donor.sha256
tar --zstd -xf openwrt-imagebuilder-*.tar.zst --strip-components=1 -C ib
. ./apk-env
python3 extract.py openwrt-qualcommbe-ipq95xx-askey_sbe1v1k-initramfs-uImage.itb
# The character device nodes come from OpenWrt at final link time.
(cd original && cpio -idm --no-absolute-filenames --no-preserve-owner -E ../paths.list <../official.cpio)
cp -a original userland
: > repositories
i=0
while read -r url; do
 dir=$R3/cache/repo$i
 mkdir -p "$dir"
 echo "$dir/packages.adb" >> repositories
 echo "${url%/*}" > "$dir/url"
 if [ ! -f "$dir/packages.adb" ]; then curl -sSfL --retry 3 "$url" -o "$dir/packages.adb"; fi
 i=$((i+1))
done < <(grep '^https://' ib/repositories|head -5)
"$APK" --keys-dir "$R3/ib/keys" verify cache/repo*/packages.adb
cut -c 67- inputs/apks.sha256 |sed "s,^,$R3/," > requests.txt
doapk query --fields name,version --format json --installed '*' >original.json
python3 retrieve.py
sha256sum -c inputs/apks.sha256
doapk add --no-scripts $(cat request)
doapk query --fields name,version --format json --installed '*' >installed.json
cmp installed.json inputs/installed.json
make -f finalize.mk all
