#!/bin/bash
set -euo pipefail
. ./env
t=$OW/target/linux
mkdir -p empty
{
 cat custom.config
 echo "CONFIG_INITRAMFS_SOURCE=\"$R3/empty $t/generic/image/initramfs-base-files.txt\""
 echo "CONFIG_INITRAMFS_ROOT_UID=$(id -u)"
 echo "CONFIG_INITRAMFS_ROOT_GID=$(id -g)"
} > cfg.local
"$OW/scripts/kconfig.pl" + + + + "$t/generic/config-6.18" "$t/qualcommbe/config-6.18" "$t/qualcommbe/ipq95xx/config-default" network.config cfg.local > "$K/.config"
make -C "$K" -j4 olddefconfig
make -C "$K" -j4 modules_prepare
make -C "$K" -j4 qcom/ipq9570-sbe1v1k.dtb
