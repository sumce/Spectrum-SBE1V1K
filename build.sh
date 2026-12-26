#!/usr/bin/env bash
# SBE1V1K, QSDK 12.5, external Kbuild. No installation or insmod.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
M=${MODULES:-"$here/modules"}
: "${LINUX:?set LINUX to the exact built IPQ95xx kernel tree}"
: "${CROSS_COMPILE:?set the OpenWrt AArch64 compiler prefix}"
export ARCH=arm64
export LC_ALL=C
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1798298958}
# Keep kernel-only command line variables out of the SSDK wrapper.
unset KERNELRELEASE MAKEFLAGS MFLAGS MAKEOVERRIDES KBUILD_EXTRA_SYMBOLS KBUILD_MODPOST_WARN
jobs=${JOBS:-3}
ds=${PPE_DS:-1}
case "$ds" in 0|1) ;; *) echo 'PPE_DS must be 0 or 1' >&2; exit 1;; esac
[ "$(cat "$LINUX/include/config/kernel.release")" = 6.12.122 ] || { echo 'Expected kernel release 6.12.122' >&2; exit 1; }
grep -q '^CONFIG_ARM64=y' "$LINUX/.config"
for symbol in qca_ecm_ct_chain qca_ecm_neigh_chain athrs_fast_nat_recv dmac_inv_range_no_dsb br_fdb_bridge_dev_get_and_hold; do
    grep -qw "$symbol" "$LINUX/Module.symvers" || { echo "Missing $symbol in the target kernel. Apply the board patch, build the kernel and keep unused exports." >&2; exit 1; }
done
tools=$(dirname "$(command -v "${CROSS_COMPILE}gcc")")
D="$M/qca-nss-dp"; E="$M/qca-nss-ecm"; F="$M/qca-nss-sfe"; P="$M/qca-nss-ppe"; S="$M/qca-ssdk"
if ! cmp -s "$D/hal/soc_ops/ipq95xx/nss_ipq95xx.h" "$D/exports/nss_dp_arch.h"; then
    cp "$D/hal/soc_ops/ipq95xx/nss_ipq95xx.h" "$D/exports/nss_dp_arch.h"
fi
inc="-I$P/drv/exports -I$P/exports -I$D/exports -I$F/exports -I$E/exports"
for sub in include include/common include/fal include/init include/sal/os include/sal/os/linux include/hsl include/hsl/phy; do inc="$inc -I$S/$sub"; done
extra="$inc -Wno-error=missing-prototypes -Wno-error=missing-declarations -Wno-error=unused-function"
pinc="-I$S/include -I$S/include/fal -I$S/include/init -I$S/include/common -I$S/include/sal/os -I$S/include/sal/os/linux -I$D/exports -I$P/exports"
# Compile PPE core before DP. Only then can the VP, VLAN and bridge modules reference DP.
ppe=(ppe-drv=y ppe-rule=y PPE_IPSEC_ENABLE=y PPE_RFS_ENABLED=y PPE_ACL_ENABLED=y
     PPE_POLICER_ENABLED=y PPE_PRIORITY_ENABLED=y PPE_MIRROR_ENABLED=y 'BUILD_ID=\"QSDK-12.5-IPQ95xx\"')
dp_opts=()
ds_opts=()
if [[ "$ds" = 1 ]]; then dp_opts+=(dp-ppe-ds=y); ds_opts+=(ppe-ds=y); fi
kmodule() {
    local directory=$1 symvers=$2 flags=$3
    shift 3
    make -j"$jobs" -C "$LINUX" M="$directory" SoC=ipq95xx \
        ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE" \
        KBUILD_EXTRA_SYMBOLS="$symvers" EXTRA_CFLAGS="$flags" "$@" modules
}
make -j"$jobs" -C "$S" SYS_PATH="$LINUX" ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE" \
    TOOL_PATH="$tools" TOOLPREFIX="$CROSS_COMPILE" KVER=6.12.122 MODULE_TYPE=KSLIB \
    SoC=ipq95xx CHIP_TYPE=APPE PTP_FEATURE=disable HNAT_FEATURE=disable MHT_ENABLE=disable \
    ISISC_ENABLE=disable SWCONFIG_FEATURE=enable \
    EXTRA_INC="-Wno-missing-prototypes -Wno-missing-declarations" LNX_TARGET=modules modules
kmodule "$P" "$S/Module.symvers" "$pinc" "${ppe[@]}"
kmodule "$D" "$S/Module.symvers $P/Module.symvers" "$extra" "${dp_opts[@]}"
kmodule "$P" "$S/Module.symvers $D/Module.symvers" "$pinc" "${ppe[@]}" ppe-vp=y vlan-mgr=y bridge-mgr=y "${ds_opts[@]}"
kmodule "$F" "$S/Module.symvers $D/Module.symvers $P/Module.symvers" "$extra" SFE_SUPPORT_IPV6=y SFE_256M_PROFILE=y
kmodule "$E" "$S/Module.symvers $D/Module.symvers $P/Module.symvers $F/Module.symvers" "$extra" \
    ECM_CLASSIFIER_DSCP_ENABLE=n ECM_FRONT_END_PPE_ENABLE=y ECM_FRONT_END_SFE_ENABLE=y \
    ECM_IPV6_ENABLE=y ECM_INTERFACE_VLAN_ENABLE=y ECM_STATE_OUTPUT_ENABLE=y \
    ECM_INTERFACE_PPPOE_ENABLE=n ECM_INTERFACE_PPP_ENABLE=n ECM_DB_CONNECTION_CROSS_REFERENCING_ENABLE=y
echo "Kbuild finished, PPE_DS=$ds"
