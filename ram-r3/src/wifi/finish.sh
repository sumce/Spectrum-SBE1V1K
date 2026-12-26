#!/usr/bin/env bash
set -eo pipefail
cd "$(dirname "$0")"
source "${R3_ENV:-../env}"
set -u
export LC_ALL=C
bash ./build.sh relink
python3 -B verify.py
mkdir -p out
while IFS= read -r -d '' src; do
  cp -p "$src" "out/${src##*/}"
done < <(find backports-7.2 -type f -name '*.ko' -print0)
(cd out; sha256sum *.ko >sha256sums)
