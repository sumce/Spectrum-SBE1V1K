#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Usage: ./apply.sh <OpenWrt 25.12.7 postinst staging root>
# Operates on a freshly built, offline rootfs. Never invoke on a live router.
set -eu
[ "$#" -eq 1 ] || { echo "usage: $0 STAGING_ROOT" >&2; exit 2; }
src="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd -P)/root"
exec python3 - "$src" "$1" <<'PY'
from pathlib import Path
import os, shutil, sys

src = Path(sys.argv[1])
root = Path(sys.argv[2]).resolve(strict=True)

def guard(ok, msg):
    if not ok:
        raise SystemExit("Board install refused: " + msg)

guard(root != Path("/") and src != root and not (root / "proc/self").exists(),
      "expected a separate offline staging tree")
for d in ("etc", "lib", "usr", "sbin", "bin"):
    guard((root / d).is_dir() and not (root / d).is_symlink(), f"unexpected /{d}")

def local(rel):
    dst = root / rel
    guard(dst.parent.resolve().is_relative_to(root), f"path outside staging tree: {rel}")
    return dst

def regular(rel):
    p = local(rel)
    guard(p.is_file() and not p.is_symlink(), f"expected file {rel}")
    return p

release = regular("etc/openwrt_release")
osrel = regular("usr/lib/os-release")
data = release.read_text()
guard("DISTRIB_RELEASE='25.12.7'" in data and "DISTRIB_ARCH='aarch64_cortex-a53'" in data,
      "wrong OpenWrt version or CPU")
guard(any(f"DISTRIB_TARGET='{board}'" in data for board in ("qualcommax/ipq807x", "qualcommbe/ipq95xx")),
      "expected qualcommax/ipq807x or qualcommbe/ipq95xx")
for name in ("etc/board.json", "etc/config/network", "etc/config/wireless", "etc/.sbe1v1k-ram-init"):
    target = local(name)
    guard(not target.is_symlink() and (not target.exists() or target.stat().st_size == 0),
          f"{name} must not be preconfigured")
for name in ("sbin/init", "sbin/kmodloader", "etc/preinit", "bin/board_detect", "bin/config_generate",
             "etc/init.d/boot", "etc/init.d/network", "usr/libexec/login.sh", "lib/preinit/82_config_generate"):
    regular(name)
# Scan both module phases. PCI binding must stay on hold until calibration.
for d in ("etc/modules.d", "etc/modules-boot.d"):
    folder = local(d)
    guard(not folder.is_symlink(), f"unexpected link {d}")
    folder.mkdir(mode=0o755, exist_ok=True)
    for file in folder.iterdir():
        if file.name == "ath12k":
            file.unlink()
        elif file.is_file():
            guard(file.resolve().is_relative_to(root), f"external modules link {file}")
            for line in file.read_text().splitlines():
                module = line.partition("#")[0].strip().replace("_", "-").split()
                if module:
                    guard(not module[0].startswith(("ath12k", "qca-ssdk", "qca-nss-", "ecm", "qcom-ppe", "pcs-qcom-ipq9574")),
                          f"unwanted autoload in {file.name}: {module[0]}")

# Remove ipq807x-only hooks, storage policy and late radio restart logic.
obsolete = [
    "etc/board.d/01_leds", "etc/hotplug.d/firmware/11-ath11k-caldata",
    "etc/hotplug.d/ieee80211/05-wifi-migrate", "etc/hotplug.d/ieee80211/11_fix_wifi_mac",
    "etc/hotplug.d/ieee80211/11-ath12k-trigger", "etc/uci-defaults/15_smp_affinity",
    "etc/uci-defaults/30_uboot-envtools", "etc/uci-defaults/ubihealthd",
    "lib/preinit/09_mount_factory_data", "lib/preinit/80_mount_root",
    "lib/upgrade/buffalo.sh", "etc/board.json",
]
for service in ("bootcount", "smp_affinity", "ubihealthd"):
    obsolete.append(f"etc/init.d/{service}")
    obsolete.extend(str(p.relative_to(root)) for p in (root / "etc/rc.d").glob(f"[SK][0-9][0-9]{service}"))
for name in obsolete:
    local(name).unlink(missing_ok=True)

for file in (root / "etc/apk/repositories.d").glob("*"):
    if file.is_file():
        regular(file.relative_to(root))
        lines = file.read_text().splitlines(keepends=True)
        kept = [s for s in lines if "/targets/qualcommax/" not in s and "/kmods/" not in s]
        if kept != lines:
            file.write_text("".join(kept))
for file in (release, osrel):
    file.write_text(file.read_text().replace("qualcommax/ipq807x", "qualcommbe/ipq95xx"))
banner = regular("etc/banner")
notice = " Spectrum SBE1V1K RAM test | Wi-Fi held | WAN manual | no flash"
if notice not in banner.read_text():
    with banner.open("a") as out:
        print(notice, file=out)

for path in sorted(src.rglob("*")):
    dest = local(path.relative_to(src))
    if path.is_dir() and not path.is_symlink():
        guard(not dest.is_symlink(), f"unexpected link {dest}")
        dest.mkdir(mode=0o755, exist_ok=True)
    else:
        dest.unlink(missing_ok=True)
        if path.is_symlink():
            dest.symlink_to(os.readlink(path))
        else:
            shutil.copy2(path, dest)
for name in ("modprobe", "insmod", "rmmod", "lsmod", "modinfo"):
    p = local("sbin/" + name)
    if not p.is_symlink() and not p.exists():
        p.symlink_to("kmodloader")
    if p.is_symlink():
        guard(os.readlink(p) in ("kmodloader", "/sbin/kmodloader", "../sbin/kmodloader"),
              f"unexpected {name} alternative")
print("Installed SBE1V1K RAM overlay (board detection, serial escape, S11 wired, WAN and Wi-Fi held)")
PY
