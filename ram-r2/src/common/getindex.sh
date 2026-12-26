#!/bin/bash
set -eu
. ./apkenv
mkdir -p cache root
grep -vE 'kmods/|routing/|telephony/|video/' ib/repositories > online
: >repositories
i=0
while read -r url; do
 dir=$RAM/cache/repo$i
 mkdir -p "$dir"
 echo "$dir/packages.adb" >> repositories
 echo "${url%/*}" > "$dir/url"
 curl -sSfL --retry 3 --max-time 120 "$url" -o "$dir/packages.adb" &
 i=$((i+1))
done <online
wait
"$APK" --keys-dir "$BASE/keys" verify cache/repo*/packages.adb
mkdir -p "$ROOT" "$RAM/ibcache"
api --initdb add
