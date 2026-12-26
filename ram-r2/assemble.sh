#!/bin/bash
set -euo pipefail
. ./environment
for v in "$@"; do
    dir="$DIR/$v"
    cd "$K"
    sh usr/gen_initramfs.sh -o "$dir/root.cpio" -u "$(id -u)" -g "$(id -g)" -d "$KBUILD_BUILD_TIMESTAMP" "$dir/root" "$O/target/linux/generic/image/initramfs-base-files.txt"
    python3 "$RAM/cpio-audit.py" "$dir/root.cpio" "$dir/root" |tee "$dir/cpio.log"
    touch "$dir/ready"
    make -j4 Image modules CONFIG_INITRAMFS_SOURCE="$dir/root.cpio" >"$dir/image.log" 2>&1
    cd "$dir"
    dt=ipq9574-sbe1v1k
    label='QSDK clocks A'
    if test "$v" = b; then dt=ipq9574-sbe1v1k-native; label='1G native B';fi
    mkdir -p check/{arch/arm64/boot/dts/qcom,usr}
    cp "$DTS/$dt.dtb" board.dtb
    cp "$K/arch/arm64/boot/Image" Image
    cp "$K/.config" check/
    cp "$K/usr/initramfs_inc_data" check/usr/
    cp "$K/Module.symvers" ./
    cp board.dtb check/arch/arm64/boot/dts/qcom/ipq9574-sbe1v1k.dtb
    cp Image check/arch/arm64/boot/
    libdeflate-gzip -f -12 -c Image >Image.gz
    sed "s/Spectrum SBE1V1K RAM test/SBE1V1K $label/g" "$RAM/image.its" >image.its
    mkimage -f image.its initramfs.itb >mkimage.log 2>&1
    mkimage -l initramfs.itb >fit.log
    python3 "$RAM/verify-fit.py" initramfs.itb --build check --cpio root.cpio --stage 0x44000000 |tee verify.log
    python3 "$RAM/verify-fit.py" initramfs.itb --stage 0x46000000 >stage46.log
    if test "$v" = a; then
        python3 "$KIT/tools/check-dtb.py" board.dtb
        python3 "$KIT/tools/check-dtb-radio.py" board.dtb
    fi
    date -u
done
