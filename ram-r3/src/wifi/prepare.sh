#!/usr/bin/env bash
set -eo pipefail
cd "$(dirname "$0")"
source "${R3_ENV:-../env}"
set -u
export LC_ALL=C
ref=4b658848a2aaf8935b8db693f96912b39777da3b
if [ -d "$OW/.git" ]; then test "$(git -C "$OW" rev-parse HEAD)" = "$ref"; fi
bash ./fetch.sh
P=$OW/package/kernel/mac80211
B=$PWD/backports-7.2
test ! -e "$B" || { echo "Existing $B, prepare in a fresh directory" >&2; exit 1; }
tar --zstd -xf backports-7.2.tar.zst
: > patches.sha256
for group in build subsys ath ath5k ath9k ath10k ath11k ath12k rt2x00 mt7601u mwl brcm rtl; do
  for patchfile in "$P/patches/$group"/*.patch; do
    echo "Applying $group/${patchfile##*/}"
    (cd "$P" && sha256sum "patches/$group/${patchfile##*/}") >> patches.sha256
    patch --batch --forward -F2 --no-backup-if-mismatch -p1 -d "$B" < "$patchfile"
  done
done
cd "$B"
rm -rf include/linux/{ssb,bcma} include/net/bluetooth
rm -f include/linux/{cordic.h,crc8.h,eeprom_93cx6.h,wl12xx.h,mhi.h} include/net/ieee80211.h backport-include/linux/bcm47xx_nvram.h
printf 'compat-wireless-7.2-20-%.12s\n' "$ref" >compat_version
test -f drivers/net/wireless/ath/ath12k/wifi7/ppe_ds.c
grep -q '^config ATH12K_PPE_DS_SUPPORT' drivers/net/wireless/ath/ath12k/Kconfig
echo "Prepared $B"
