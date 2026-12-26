#!/bin/bash
set -eu
base=https://downloads.openwrt.org/releases/25.12.7
target=$base/targets/qualcommax/ipq807x
fetch(){ curl -sSfL --retry 2 --max-time 180 -D "$2.h" "$1" -o "$2"; }
fetch "$target/openwrt-25.12.7-qualcommax-ipq807x.manifest" pkg.manifest &
fetch "$target/packages/" core.html &
fetch "$base/packages/aarch64_cortex-a53/base/" base.html &
fetch "$base/packages/aarch64_cortex-a53/packages/" pkgs.html &
fetch "$target/openwrt-imagebuilder-25.12.7-qualcommax-ipq807x.Linux-x86_64.tar.zst" ib.tar.zst
echo "69fb366b8b8d21f458ce336c3a1c5f4483b676556a283d1b2c579096bce87133  ib.tar.zst" | sha256sum -c -
mkdir -p ib; tar --zstd -xf ib.tar.zst --strip-components=1 -C ib
wait
