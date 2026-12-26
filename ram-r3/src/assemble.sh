#!/bin/bash
set -euo pipefail
. ./env
export WIFI=${WIFI:-$R3/../r3-wifi}
mkdir -p checks fit
test -s "$K/Module.symvers"
test -s "$WIFI/out/ath12k_wifi7.ko"
grep -q 'IS_ENABLED(CONFIG_INITRAMFS_FORCE) && mmc_card_mmc(card)' "$K/drivers/mmc/core/block.c"
python3 make-root.py |tee checks/stage.txt
python3 check-root.py rootfs |tee checks/root.txt
python3 check-modules.py |tee checks/modules.txt
# Keep the compression, permissions and special character devices from OpenWrt.
src="$R3/rootfs $OW/target/linux/generic/image/initramfs-base-files.txt"
"$K/scripts/config" --file "$K/.config" --set-str INITRAMFS_SOURCE "$src"
make -C "$K" -j4 olddefconfig >final-link.log 2>&1
rm -f "$K/usr/initramfs_data.cpio" "$K/usr/initramfs_inc_data"
make -C "$K" -j4 Image modules qcom/ipq9570-sbe1v1k.dtb >>final-link.log 2>&1
python3 check-modules.py >checks/modules-final.txt
cmp checks/modules.txt checks/modules-final.txt
python3 cpio-audit.py "$K/usr/initramfs_data.cpio" rootfs |tee checks/cpio.txt
cp "$K/arch/arm64/boot/Image" fit/Image
cp "$K/arch/arm64/boot/dts/qcom/ipq9570-sbe1v1k.dtb" fit/board.dtb
(
cd fit
libdeflate-gzip -f -12 -c Image >Image.gz
"$OW/scripts/mkits.sh" -D "askey_sbe1v1k" -o image.its -k Image.gz -C gzip -d board.dtb \
    -a 0x42200000 -e 0x42200000 -c config@rtq7300t-rev0 -A arm64 -v 6.18.66
mkimage -f image.its initramfs.itb > ../checks/mkimage.txt 2>&1
mkimage -l initramfs.itb | tee ../checks/fit.txt
)
for stage in 0x80000000 0x46000000 0x44000000; do
    python3 verify-fit.py fit/initramfs.itb --stage "$stage" --build "$K" |tee "checks/fit-$stage.txt"
done
(cd fit && sha256sum initramfs.itb > SHA256SUMS && sha256sum -c SHA256SUMS)
