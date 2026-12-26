#!/usr/bin/env bash
# Run in an EMPTY build directory with a dedicated OpenWrt checkout already patched by apply.sh.
set -euo pipefail
kit=$(cd "$(dirname "$0")/.." && pwd)
ow=$(cd "${1:?path to OpenWrt v25.12.7 after apply.sh}" && pwd)
sdk=$(cd "${2:?path to extracted 25.12.7 A53 SDK}" && pwd)
archive=$(realpath "${3:?path to linux-6.12.122.tar.xz}")
jobs=${JOBS:-4}
export LC_ALL=C
export ARCH=arm64 CROSS_COMPILE=aarch64-openwrt-linux-musl-
export STAGING_DIR="$sdk/staging_dir/target-aarch64_cortex-a53_musl"
export STAGING_DIR_HOST="$sdk/staging_dir/host"
export PATH="$sdk/staging_dir/toolchain-aarch64_cortex-a53_gcc-14.3.0_musl/bin:/usr/bin:/bin:$STAGING_DIR_HOST/bin:$STAGING_DIR_HOST/sbin:$PATH"
export BISON_PKGDATADIR="$STAGING_DIR_HOST/share/bison" M4="$STAGING_DIR_HOST/bin/m4"
export HOST_EXTRACFLAGS="-I$STAGING_DIR_HOST/include"
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=builder KBUILD_BUILD_TIMESTAMP='Sun Dec 20 00:00:00 UTC 2026'
export LINUX="$PWD/linux-6.12.122"
test ! -e "$LINUX" && test ! -e "$PWD/modules" || { echo 'Choose a fresh build directory' >&2; exit 1; }
T="$ow/target/linux"
test -e "$T/qualcommbe/patches-6.12/0404-net-add-ecm-observers.patch"
echo "9996dbb27157f37ead16b49d64fef540a5a49e87165aeb129dd088d1dfc18f3a  $archive" | sha256sum -c -
tar -xJf "$archive"
cp -a "$T/generic/files/." "$T/qualcommbe/files/." "$LINUX/"
for d in generic/backport generic/pending generic/hack qualcommbe/patches; do
    "$ow/scripts/patch-kernel.sh" "$LINUX" "$T/$d-6.12"
done
"$ow/scripts/kconfig.pl" + + + "$T/generic/config-6.12" "$T/qualcommbe/config-6.12" \
  "$T/qualcommbe/ipq95xx/config-default" "$kit/tools/verify.config" > "$LINUX/.config"
kbuild() { make -C "$LINUX" -j"$jobs" "$@"; }
kbuild olddefconfig
kbuild modules_prepare
kbuild qcom/ipq9574-sbe1v1k.dtb
python3 "$kit/tools/check-dtb-radio.py" "$LINUX/arch/arm64/boot/dts/qcom/ipq9574-sbe1v1k.dtb"
python3 "$kit/tools/check-dtb.py" "$LINUX/arch/arm64/boot/dts/qcom/ipq9574-sbe1v1k.dtb"
kbuild vmlinux modules
cp -R "$kit/modules" "$PWD/modules"
MODULES="$PWD/modules" bash "$kit/build.sh"
