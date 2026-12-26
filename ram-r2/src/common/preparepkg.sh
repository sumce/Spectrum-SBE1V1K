#!/bin/bash
set -eu
. ./apkenv
mkdir -p meta/etc/sbe1v1k "$ROOT"
for n in NF_TABLES NF_CONNTRACK NFT_NAT NFT_FIB NFT_FIB_INET NFT_MASQ NF_FLOW_TABLE NFT_FLOW_OFFLOAD; do
 grep -Fxq "CONFIG_${n}=y" build.config || { echo "Missing nft $n"; exit 1; }
done
kv=6.12.122~$(sha256sum build.config|cut -c1-32)-r1
echo "$kv" >meta/etc/sbe1v1k/kernel-config-id
"$HOST/bin/fakeroot" "$APK" mkpkg -I name:kernel -I version:"$kv" -I arch:aarch64_cortex-a53 -I license:GPL-2.0-only \
 -I 'description:IPQ95xx RAM-test kernel with nftables, routing, FIB, NAT and flowtable built in' \
 -I 'provides:kmod-nft-core=6.12.122-r1 kmod-nft-fib=6.12.122-r1 kmod-nft-nat=6.12.122-r1 kmod-nft-offload=6.12.122-r1' \
 -F "$RAM/meta" -o "$RAM/kernel-meta.apk"
"$HOST/bin/fakeroot" "$APK" --arch aarch64_cortex-a53 --root "$ROOT" --repositories-file /dev/null --no-network --cache-dir "$RAM/ibcache" --no-logfile --initdb add --allow-untrusted --no-scripts "$RAM/kernel-meta.apk"
api add --no-scripts --simulate $(cat request) > solve.log
head -8 solve.log; tail -4 solve.log
