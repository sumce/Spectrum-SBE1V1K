#!/usr/bin/env bash
set -eo pipefail
cd "$(dirname "$0")"
source "${R3_ENV:-../env}"
set -u
W=$PWD
B=$W/backports-7.2
test -f "$K/include/generated/autoconf.h"
test -x "$K/scripts/mod/modpost"
test -f "$K/include/linux/soc/qcom/ppe-ds.h"
args=(-j2 -C "$B" KLIB_BUILD="$K" KLIB=/lib/modules/6.18.66 MODPROBE=true KERNEL_SUBLEVEL=18 KBUILD_LDFLAGS_MODULE_PREREQ= ARCH=arm64 CROSS_COMPILE="$CROSS_COMPILE" "CFLAGS_MODULE=-I$B/include -ffile-prefix-map=$B=backports-7.2 -ffile-prefix-map=$K=linux-6.18.66")
case "${1:-all}" in
  config|trial|all)
    cp wifi.config "$B/.config"
    make "${args[@]}" allnoconfig
    for option in CFG80211=m MAC80211=m ATH_COMMON=m QCOM_QMI_HELPERS=m ATH12K=m ATH12K_PPE_DS_SUPPORT=y; do
      grep -Fx "CPTCFG_$option" "$B/.config" || { echo "missing $option"; exit 1; }
    done
    cp "$B/.config" config.resolved
    [[ ${1:-all} != config ]] || exit 0
    ;;
  relink) test -e "$B/.config" ;;
  *) echo 'build.sh {config|trial|all|relink}' >&2;exit 1;;
esac
if [[ ${1:-all} == trial ]]; then
  make "${args[@]}" KBUILD_MODPOST_WARN=1 modules
  exit 0
fi
test -s "$K/Module.symvers"
grep -q 'qcom_ppe_ds_register' "$K/Module.symvers"
rm -f "$B/Module.symvers" "$B/.Module.symvers.cmd"
make "${args[@]}" KBUILD_MODPOST_WARN= modules
