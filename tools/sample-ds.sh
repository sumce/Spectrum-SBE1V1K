#!/bin/sh
# Read-only measurements on one SBE1V1K, no debugfs writes and no generated traffic.
set -eu
sec=${1:-10}
case "$sec" in ''|*[!0-9]*) echo "Expected 1-600 seconds" >&2; exit 2;; esac
[ "$sec" -ge 1 ] && [ "$sec" -le 600 ] || exit 2
sys=${SYS_ROOT:-/sys}
dbg="$sys/kernel/debug"
node="$dbg/qca-nss-ppe/ppe_ds/ppe_ds_node_stats"
param="$sys/module/ath12k/parameters/ppe_ds"
[ -r "$param" ] || { echo 'ath12k PPE-DS parameter missing' >&2; exit 2; }
[ "$(cat "$param")" = Y ] || { echo 'ppe_ds is disabled' >&2; exit 2; }
[ -r "$node" ] || { echo "Missing $node" >&2; exit 2; }
tmp=$(mktemp -d /tmp/ath12k-ds.XXXXXX)
trap 'rm -f "$tmp/first" "$tmp/last"; rmdir "$tmp"' EXIT
trap 'exit 1' HUP INT TERM
snapshot() {
    for file in "$dbg"/ath12k/*/direct_switch; do
        [ -r "$file" ] || { echo 'No direct_switch file found' >&2; return 2; }
        radio=${file%/*}
        printf 'radio %s\n' "${radio##*/}"
        cat "$file"
    done
    cat "$node"
    for proto in ipv4 ipv6; do
        path="$dbg/ecm/ecm_ppe_${proto}/accelerated_count"
        if [ -r "$path" ]; then printf 'ecm_%s %s\n' "$proto" "$(cat "$path")"; fi
    done
}
snapshot >"$tmp/first"
sleep "$sec"
snapshot >"$tmp/last"
cat "$tmp/last"
awk '
FNR==1 {sample++}
/^radio / { dev=$2; radio[dev]=1; next }
/^vp:/ { next }
/^(started|tx_complete|tx_acked):/ {
    for(i=1;i<=NF;i++) {
        split($i,a,":")
        if (a[2] !~ /^[0-9]+$/) bad=1
        v[sample,dev,a[1]]=a[2]+0
    }
    next
}
/^Node / { n=$2; next }
/^[TR]x pkts / { node[sample,n,$1]=$3+0; ids[n]=1 }
END {
    split("started stopped faulted peers tx_complete rx_recycled bad_cookie tx_exception tx_acked tx_dropped",keys," ")
    for(r in radio) {
        printf "%s",r
        for(i=1;i<=10;i++) {
            k=keys[i]
            if(!((1,r,k) in v) || !((2,r,k) in v)) bad=1
            if(i<5) continue
            delta=v[2,r,k]-v[1,r,k]
            if(delta<0) bad=1
            printf " %s_delta=%.0f",k,delta
        }
        print ""
        for(j=1;j<=2;j++)
            if(v[j,r,"bad_cookie"] || v[j,r,"stopped"] || v[j,r,"faulted"]) bad=1
    }
    for(id in ids) {
        x=node[2,id,"Tx"]-node[1,id,"Tx"]; y=node[2,id,"Rx"]-node[1,id,"Rx"]
        if(x<0 || y<0) bad=1
        printf "Node %s Tx_delta=%.0f Rx_delta=%.0f\n", id,x,y
    }
    if(bad) { print "STOP: invalid sample, reset, bad cookie or stopped/faulted radio"; exit 1 }
    print "Check both directions, the VP and ECM flow under isolated traffic. Counters alone do not prove offload."
}' "$tmp/first" "$tmp/last"
