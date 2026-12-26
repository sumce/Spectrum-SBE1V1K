#!/bin/bash
# Linux x86_64. Build only a RAM FIT. No flash image is produced.
set -euo pipefail
cd "$(dirname "$0")"
. ./env
for d in "$OW" "$SDK"; do
 case "$d" in /*) ;; *) echo "OW and SDK must be absolute paths" >&2; exit 1;; esac
 case "$d" in *' '*) echo "Use paths without spaces" >&2; exit 1;; esac
done
case "$R3" in *' '*) echo "Use a path without spaces" >&2; exit 1;; esac
test "$(id -u)" -ne 0 || { echo 'Run as a normal user'; exit 1; }
for f in "$K" rootfs wifi/backports-7.2; do
 test ! -e "$f" || { echo "Use a clean directory: $f already exists" >&2; exit 1; }
done
ref=4b658848a2aaf8935b8db693f96912b39777da3b
fetch_checked() {
 local filename="$1" url="$2" hash="$3"
 if ! test -f "$filename"; then
  curl -fsSL --retry 3 --connect-timeout 20 "$url" -o "$filename.part"
  mv "$filename.part" "$filename"
 fi
 echo "$hash  $filename" | sha256sum -c -
}
if ! test -d "$OW/.git"; then
 git init -q "$OW"
 git -C "$OW" fetch --depth=1 https://github.com/LS3434/openwrt-sbe1v1k.git "$ref"
 git -C "$OW" checkout --detach FETCH_HEAD
fi
test "$(git -C "$OW" rev-parse HEAD)" = "$ref"
test -z "$(git -C "$OW" status --porcelain)"
if ! test -d "$TCD/bin"; then
 name=openwrt-sdk-25.12.7-qualcommax-ipq807x_gcc-14.3.0_musl.Linux-x86_64.tar.zst
 fetch_checked "$name" "https://downloads.openwrt.org/releases/25.12.7/targets/qualcommax/ipq807x/$name" 9f59f229134edd10521078efe3ea4499d47e773a9cf65e752a1a4f495c334850
 mkdir -p "$SDK"
 tar --zstd -xf "$name" --strip-components=1 -C "$SDK"
fi
"${CROSS_COMPILE}gcc" -dumpmachine |grep aarch64
if ! test -f userland/init; then
 if test -f inputs/userland.tar.zst; then
  (cd inputs && sha256sum -c userland.sha256)
  tar --zstd --no-same-owner -xf inputs/userland.tar.zst
 else
  bash userspace.sh
 fi
fi
fetch_checked linux-6.18.66.tar.xz https://cdn.kernel.org/pub/linux/kernel/v6.x/linux-6.18.66.tar.xz ec20b4abccab56c0656ae93aa869d650b3436edb6a88cf557b66fb44911811a9
bash prepare.sh >prepare.log 2>&1
patch -F0 -d "$K" -p1 < protect.patch
patch -F0 -d "$K" -p1 < pcie.patch
bash config.sh >kconfig.log 2>&1
make -C "$K" -j4 Image modules >kernel.log 2>&1
bash wifi/prepare.sh >wifi/prepare.log 2>&1
bash wifi/build.sh config >wifi/config.log 2>&1
bash wifi/finish.sh >wifi/final.log 2>&1
bash assemble.sh
