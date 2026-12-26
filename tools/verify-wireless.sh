#!/usr/bin/env bash
# Run after verify-kernel.sh and a PPE_DS=1 build against that same kernel.
# Arguments: patched OpenWrt source, extracted A53 SDK, backports-6.18.67.tar.zst.
# PREPARE_ONLY=1 stops after source, exported headers and Kconfig verification.
set -euo pipefail
fail() { printf 'verify-wireless: %s\n' "$*" >&2; exit 1; }
ow=$(cd "${1:?path to OpenWrt v25.12.7 after apply.sh}" && pwd -P)
sdk=$(cd "${2:?path to extracted OpenWrt 25.12.7 A53 SDK}" && pwd -P)
archive=$(realpath "${3:?path to backports-6.18.67.tar.zst}")
kernel=$(cd "${LINUX:-$PWD/linux-6.12.122}" && pwd -P)
modules=$(cd "${MODULES:-$PWD/modules}" && pwd -P)
work=$(realpath -m "${WIRELESS_WORK:-$PWD/wireless}")
jobs=${JOBS:-3}
[[ "$jobs" =~ ^[1-9][0-9]*$ ]] || fail "JOBS must be a positive integer"
case "${PREPARE_ONLY:-0}" in 0|1) ;; *) fail 'PREPARE_ONLY must be 0 or 1' ;; esac
# Kbuild treats these values as whitespace-delimited lists.
for path in "$sdk" "$kernel" "$modules" "$work"; do
    [[ "$path" != *[[:space:]]* ]] || fail "Choose build paths without whitespace: $path"
done
export LC_ALL=C ARCH=arm64 CROSS_COMPILE=aarch64-openwrt-linux-musl-
export STAGING_DIR="$sdk/staging_dir/target-aarch64_cortex-a53_musl"
export STAGING_DIR_HOST="$sdk/staging_dir/host"
export PATH="$sdk/staging_dir/toolchain-aarch64_cortex-a53_gcc-14.3.0_musl/bin:/usr/bin:/bin:$STAGING_DIR_HOST/bin:$STAGING_DIR_HOST/sbin:$PATH"
export BISON_PKGDATADIR="$STAGING_DIR_HOST/share/bison" M4="$STAGING_DIR_HOST/bin/m4"
export HOST_EXTRACFLAGS="-I$STAGING_DIR_HOST/include"
export KBUILD_BUILD_USER=openwrt KBUILD_BUILD_HOST=builder KBUILD_BUILD_TIMESTAMP='Sun Dec 20 00:00:00 UTC 2026'
unset KERNELRELEASE KERNELVERSION MAKEFLAGS MFLAGS MAKEOVERRIDES KBUILD_EXTRA_SYMBOLS KBUILD_MODPOST_WARN KCONFIG_CONFIG
for command in make patch zstd tar sha256sum "${CROSS_COMPILE}gcc" "${CROSS_COMPILE}nm" "${CROSS_COMPILE}readelf"; do
    command -v "$command" >/dev/null || fail "Missing $command"
done

mac="$ow/package/kernel/mac80211"
patches="$mac/patches"
dp="$modules/qca-nss-dp"
ppe="$modules/qca-nss-ppe"
[[ -s "$patches/ath12k/999-sbe1v1k-ath12k-ppe-ds.patch" ]] || fail 'Missing integrated Wi-Fi patch. Run apply.sh first.'
grep -qx 'PKG_VERSION:=6\.18\.67' "$mac/Makefile" || fail 'Expected backports 6.18.67'
[[ $(cat "$kernel/include/config/kernel.release") == 6.12.122 ]] || fail 'Expected Linux 6.12.122'
for config in ARM64 PCI PCI_MSI FW_LOADER OF MHI_BUS QRTR QRTR_MHI CRYPTO_MICHAEL_MIC; do
    grep -Eq "^CONFIG_${config}=[ym]$" "$kernel/.config" || fail "Missing CONFIG_$config. Use the wireless kernel config."
done
if grep -Eq '^CONFIG_QCOM_QMI_HELPERS=[ym]$' "$kernel/.config"; then
    fail 'Use the backported QMI helper only. Disable CONFIG_QCOM_QMI_HELPERS in the kernel and rebuild.'
fi
for file in "$kernel/Module.symvers" "$dp/Module.symvers" "$ppe/Module.symvers"; do
    [[ -s "$file" ]] || fail "Missing symbol table $file"
done
for sym in ppe_ds_wlan_inst_register ppe_ds_wlan_set_buffer_geometry ppe_ds_wlan_set_poll_mode ppe_vp_alloc ppe_drv_iface_port_idx_get; do
    grep -qw "$sym" "$ppe/Module.symvers" || fail "Missing $sym in $ppe/Module.symvers. Build the updated PPE core, VP and DS together."
done
grep -qw nss_dp_ppeds_get_ops "$dp/Module.symvers" || fail 'Rebuild DP with PPE_DS=1'
printf '%s  %s\n' 6c73e62e94ac5c8fcf3c7494a3692744cc4dd3dfe8da2a22539639ef7f39c70e "$archive" | sha256sum -c -
mkdir "$work" || fail 'Set WIRELESS_WORK to a fresh directory name'
stage="$work/include/sbe1v1k-qsdk"
back="$work/backports-6.18.67"
mkdir -p "$stage" "$work/unused"
for directory in "$ppe/drv/exports" "$ppe/drv/ppe_ds/exports" "$dp/exports"; do
    for header in "$directory"/*.h; do
        [[ -f "$header" ]] || fail "Missing headers under $directory"
        dest="$stage/${header##*/}"
        [[ ! -e "$dest" ]] || fail "Duplicate QSDK header basename: ${header##*/}"
        cp "$header" "$dest"
    done
done
for header in nss_dp_arch.h ppe_drv.h ppe_ds_wlan.h nss_dp_ppeds.h; do
    [[ -s "$stage/$header" ]] || fail "Missing $header in staged QSDK headers"
done
tar --zstd -xf "$archive" -C "$work"
# Follow package/kernel/mac80211/Makefile Build/Patch order. The 999 patch
# includes both the BDF selector and PPE-DS. Do not add another BDF patch.
count=0
for family in build subsys ath ath5k ath9k ath10k ath11k ath12k rt2x00 mt7601u mwl brcm rtl; do
    for p in "$patches/$family"/*.patch; do
        [[ -s "$p" ]] || fail "Missing patches under $patches/$family"
        printf 'Applying %s\n' "$p" >> "$work/patch.log"
        patch --batch --forward --fuzz=0 -p1 -d "$back" < "$p" >> "$work/patch.log" 2>&1 ||
            fail "Patch failed: $p. See $work/patch.log"
        count=$((count + 1))
    done
done
echo "Applied $count OpenWrt wireless patches"
# Exclude the same backport headers as OpenWrt Build/Prepare.
for f in include/linux/{ssb,bcma,cordic.h,crc8.h,eeprom_93cx6.h,wl12xx.h,mhi.h} \
         include/net/{bluetooth,ieee80211.h} backport-include/linux/bcm47xx_nvram.h; do
    if [[ -e "$back/$f" ]]; then
        mkdir -p "$work/unused/${f%/*}"
        mv "$back/$f" "$work/unused/$f"
    fi
done
ath="$back/drivers/net/wireless/ath/ath12k"
grep -q 'qcom,calibration-variant' "$ath/core.c" || fail "Missing device tree BDF selector"
test -s "$ath/qsdk_ds.c" && test -s "$ath/ppe_ds.c" || fail "Missing QSDK or ath12k DS client"
echo compat-wireless-6.18.67 > "$back/compat_version"
cat > "$back/.config" <<'CFG'
CPTCFG_CFG80211=m
CPTCFG_MAC80211=m
CPTCFG_CFG80211_CERTIFICATION_ONUS=y
CPTCFG_MAC80211_RC_MINSTREL=y
CPTCFG_MAC80211_RC_MINSTREL_HT=y
CPTCFG_MAC80211_RC_DEFAULT_MINSTREL=y
CPTCFG_MAC80211_MESH=y
CPTCFG_WLAN=y
CPTCFG_WLAN_VENDOR_ATH=y
CPTCFG_ATH_COMMON=m
CPTCFG_QCOM_QMI_HELPERS=m
CPTCFG_ATH12K=m
CPTCFG_CFG80211_DEBUGFS=y
CPTCFG_MAC80211_DEBUGFS=y
CPTCFG_ATH12K_DEBUGFS=y
CPTCFG_ATH12K_PPE_DS_SUPPORT=y
CFG

args=(KLIB_BUILD="$kernel" KLIB=/lib/modules/6.12.122 MODPROBE=true KERNEL_SUBLEVEL=12
      KBUILD_LDFLAGS_MODULE_PREREQ= ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE"
      "EXTRA_CFLAGS=-I$back/include -I$stage -I$work/include"
      "KBUILD_EXTRA_SYMBOLS=$ppe/Module.symvers $dp/Module.symvers")
backport_make() { make -C "$back" -j"$jobs" "${args[@]}" "$@"; }
backport_make olddefconfig
for opt in CFG80211=m MAC80211=m ATH_COMMON=m QCOM_QMI_HELPERS=m ATH12K=m ATH12K_PPE_DS_SUPPORT=y; do
    grep -qx "CPTCFG_$opt" "$back/.config" || fail "Backports did not select CPTCFG_$opt"
done
if [[ "${PREPARE_ONLY:-0}" == 1 ]]; then
    echo "Prepared $back. No wireless modules compiled."
    exit 0
fi
backport_make modules
ko="$ath/ath12k.ko"
[[ -s "$ko" ]] || fail "Missing $ko"
"${CROSS_COMPILE}readelf" -h "$ko" > "$work/ath12k.elf"
"${CROSS_COMPILE}readelf" -p .modinfo "$ko" > "$work/ath12k.modinfo"
"${CROSS_COMPILE}nm" -u "$ko" | awk '{print $NF}' > "$work/ath12k.imports"
grep -q 'Machine:.*AArch64' "$work/ath12k.elf" || fail 'Not AArch64'
grep -q 'vermagic=6\.12\.122 ' "$work/ath12k.modinfo" || fail 'Wrong kernel release'
grep -q 'parmtype=ppe_ds:bool' "$work/ath12k.modinfo" || fail 'Missing ppe_ds module parameter'
for sym in ppe_ds_wlan_inst_register ppe_ds_wlan_inst_start ppe_ds_wlan_set_poll_mode ppe_vp_alloc; do
    grep -qx "$sym" "$work/ath12k.imports" || fail "Missing QSDK import: $sym"
done
grep -E 'vermagic=|depends=|parmtype=ppe_ds:' "$work/ath12k.modinfo"
echo "PASS: $ko built and linked for the supplied Linux and QSDK trees. No installation or runtime test."
