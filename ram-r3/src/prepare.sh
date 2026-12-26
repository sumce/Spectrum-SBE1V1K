#!/bin/bash
set -euo pipefail
. ./env
echo "ec20b4abccab56c0656ae93aa869d650b3436edb6a88cf557b66fb44911811a9  linux-6.18.66.tar.xz" | sha256sum -c -
tar -xJf linux-6.18.66.tar.xz
t="$OW/target/linux"
cp -a "$t/generic/files/." "$K/"
for d in generic/backport generic/pending generic/hack qualcommbe/patches; do
  "$OW/scripts/patch-kernel.sh" "$K" "$t/$d-6.18"
done
cp -a "$t/qualcommbe/dts/." "$K/arch/arm64/boot/dts/qcom/"
echo 'patches done'
