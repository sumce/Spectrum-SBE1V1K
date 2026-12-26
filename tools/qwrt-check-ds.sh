#!/bin/sh
# Read-only, BusyBox compatible. No driver or configuration changes.
set -eu
secs=${1:-10}
case "$secs" in ''|*[!0-9]*|0|???*) echo '用法  sh qwrt-check-ds.sh [1-99]' >&2; exit 2;; esac
[ "$secs" -ge 1 ] || exit 2
for f in /ini/global.ini /ini/internal/QCN9224_i.ini; do
    if [ -r "$f" ]; then
        printf '%s\n' "$f"
        grep -E '^(ppe_ds_enable|mldev_mode_ap|ppeds_wifi_soc_cfg)=' "$f" || :
    fi
done
if command -v uci >/dev/null 2>&1; then
    uci -q show wireless | grep -E '\.(mldev_mode_ap|ppe_vp|ppe_ds_enable)=' || :
fi
stats=/sys/kernel/debug/qca-nss-ppe/ppe_ds/ppe_ds_node_stats
if [ ! -r "$stats" ]; then
    echo "无法读取 $stats，请检查 debugfs、权限和模块版本。当前结果不能判断是否启用 DS。" >&2
    exit 1
fi
first=$(cat "$stats")
echo "请让 Wi-Fi 客户端与有线主机持续双向传输，采样 ${secs} 秒。"
sleep "$secs"
last=$(cat "$stats")
printf '%s\n%s\n%s\n' "$first" '---' "$last" | awk '
BEGIN { phase=0; found=0 }
$1=="---" { phase=1; next }
$1=="Node" && $2~/^[0-9]+$/ { n=$2; next }
($1=="Tx" || $1=="Rx") && $2=="pkts" && $3~/^[0-9]+$/ {
    k=n ":" $1
    if (!phase) { prev[k]=$3; next }
    if (k in prev) {
        found++
        if (($3+0)<(prev[k]+0)) printf "Node %s %s 计数器重置，需重新采样\n",n,$1
        else printf "Node %s %s 增加 %.0f 包\n", n, $1, $3-prev[k]
    }
}
END { if (!found) { print "未识别到匹配的 DS 计数器，不能判断。"; exit 1 } }'
echo '请核对活跃节点与本次传输是否对应。增量为零时还需排查流量路径、配置和驱动状态。'
