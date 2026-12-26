#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
f=backports-7.2.tar.zst
sha=6ec76a4cb0988b5382b2fc5053610a56ada90b8ef6a5a4f2807cd433badb9454
check() { echo "$sha  $1" | sha256sum -c - ; }
if test -f "$f"; then check "$f"; exit 0; fi
for u in "https://sources.openwrt.org/$f" "https://github.com/openwrt/backports/releases/download/backports-v7.2/$f"; do
  echo "$u"
  if curl --fail --location --show-error --max-time 150 --connect-timeout 12 --retry 2 -o "$f.part" "$u" && check "$f.part"; then mv "$f.part" "$f"; exit 0; fi
done
exit 1
