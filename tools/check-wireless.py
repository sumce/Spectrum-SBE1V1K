#!/usr/bin/env python3
"""Check the actual kernel, backports and QSDK export sets used by the test build."""
import hashlib, os, pathlib, subprocess, sys

Path = pathlib.Path
base = Path(os.environ.get("MODULES","modules"))
linux = Path(os.environ.get("LINUX","linux-6.12.122"))
back = Path(os.environ.get("WIRELESS_WORK","wireless"))/"backports-6.18.67"
cc = os.environ.get("CROSS_COMPILE","aarch64-openwrt-linux-musl-")
def run(*cmd):
    return subprocess.check_output(cmd, text=True, env={**os.environ, "LC_ALL":"C"})
def require(cond,msg):
    if not cond:
        sys.exit(msg)

exports={}
for path in [linux,back,base/"qca-nss-ppe",base/"qca-nss-dp"]:
    for ln in (path/"Module.symvers").read_text().splitlines():
        fields=ln.split()
        if len(fields)>=3:
            exports[fields[1]]=Path(fields[2]).name
files=sorted(back.rglob("*.ko"))
need={"ath12k.ko","ath.ko","mac80211.ko","cfg80211.ko","compat.ko","qmi_helpers.ko"}
require(need <= {p.name for p in files}, "Missing backports modules")
required=set("""ppe_ds_wlan_inst_alloc ppe_ds_wlan_inst_register ppe_ds_wlan_inst_start
ppe_ds_wlan_inst_stop ppe_ds_wlan_inst_free ppe_ds_wlan_set_buffer_geometry
ppe_ds_wlan_set_poll_mode ppe_ds_wlan_is_stopped ppe_ds_wlan_refill_ready
ppe_ds_wlan_get_queue ppe_ds_wlan_sync ppe_vp_alloc ppe_vp_free
ppe_drv_iface_ucast_queue_set qca_ecm_neigh_chain""".split())
print("Backports 6.18.67, kernel 6.12.122, AArch64, compiler",run(cc+"gcc","-dumpfullversion").strip())
magic=set()
for ko in files:
    elf=run(cc+"readelf","-h",ko)
    require("AArch64" in elf and "ELF64" in elf, ko.name+" machine mismatch")
    mod=run(cc+"readelf","-p",".modinfo",ko)
    version=next(line.split("vermagic=")[1].strip() for line in mod.splitlines() if "vermagic=" in line)
    require(version.startswith("6.12.122 "),version)
    magic.add(version)
    imports={l.split()[1] for l in run(cc+"nm","-u",ko).splitlines() if l.strip().startswith("U ")}
    require(imports <= exports.keys(),f"{ko.name} missing exports: {sorted(imports-exports.keys())}")
    print(ko.name,"imports",len(imports),"unresolved 0")
    if ko.name=="ath12k.ko":
        require(required <= imports, "Missing direct switch imports: "+str(sorted(required-imports)))
        require("parmtype=ppe_ds:bool" in mod,"No ppe_ds parameter")
        require(b"direct_switch\0" in ko.read_bytes(),"Missing debugfs telemetry")
        print(" sha256", hashlib.sha256(ko.read_bytes()).hexdigest())
        print(" depends",next(l.split("depends=")[1] for l in mod.splitlines() if "depends=" in l))
        for symbol in sorted(imports):
            if symbol.startswith(("ppe_","qca_ecm_")):
                print(" ",symbol,"<-",exports[symbol])
require(len(magic)==1,"vermagic mismatch")
print("vermagic =",magic.pop())
print("PASS",len(files),"wireless modules. Static linkage only. No hardware test.")
