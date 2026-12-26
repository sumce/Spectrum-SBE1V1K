#!/usr/bin/env bash
set -eu
here=$(cd "$(dirname "$0")" && pwd)
target=$(cd "${1:?pass the path to a clean checkout of OpenWrt v25.12.7}" && pwd)
cd "$target"
test "$(git rev-parse HEAD)" = 9b2171e9c4934faed2e074f9075c26686b55b505 || { echo 'Requires v25.12.7' >&2; exit 1; }
pkg=package/kernel/sbe1v1k-qsdk
test ! -e "$pkg" || { echo "$pkg already exists" >&2; exit 1; }
client=999-sbe1v1k-ath12k-ppe-ds.patch
dest=package/kernel/mac80211/patches/ath12k/$client
test ! -e "$dest" && test -s "$here/patches/$client" && test -d "$here/modules/qca-ssdk" || { echo 'Check patch and module sources' >&2; exit 1; }
# The radio patch extends files created by the board patch.
tmp=$(mktemp -d)
trap 'rm -f "$tmp/index" "$tmp/index.lock"; rmdir "$tmp"' EXIT
export GIT_INDEX_FILE="$tmp/index"
git read-tree HEAD
for p in openwrt-board openwrt-radio openwrt-mac80211; do
    git apply --cached --whitespace=nowarn "$here/patches/$p.patch"
done
git diff --cached --binary HEAD | git apply --whitespace=nowarn -
unset GIT_INDEX_FILE
cp "$here/patches/$client" "$dest"
mkdir -p "$pkg/src"
cp "$here/package/Makefile" "$pkg/"
cp "$here/build.sh" "$pkg/src/"
cp -R "$here/modules" "$pkg/src/"
echo 'Applied SBE1V1K board, QSDK and ath12k Direct Switch support. Existing .config left untouched.'
