#!/usr/bin/env python3
"""Extract this board's own calibration from an offline 0:ART partition file.
No raw device access. Use only on the owner’s private build machine.
"""
import argparse
import hashlib
import os
from pathlib import Path
import stat

# OpenWrt 31c49dd07660a8c9a3b8a34f6fb66ec37244c948
# target/linux/qualcommbe/ipq95xx/base-files/etc/hotplug.d/firmware/11-ath12k-caldata
RADIOS = ((1, 0x58800), (2, 0x8A800), (3, 0xBC800))
SIZE = 0x2D000


def extract(art, output):
    if not stat.S_ISREG(art.lstat().st_mode):
        raise ValueError("Use a local regular-file backup of the 0:ART partition only")
    blobs = {}
    with art.open('rb') as src:
        if not stat.S_ISREG(os.fstat(src.fileno()).st_mode):
            raise ValueError("Expected a regular file")
        header = src.read(4096 + 8)
        if header[512:520] == b"EFI PART" or header[4096:4104] == b"EFI PART":
            raise ValueError("Whole-disk image detected, expected the 0:ART partition only")
        for domain, offset in RADIOS:
            src.seek(offset)
            block = src.read(SIZE)
            if len(block) != SIZE or len(set(block)) < 3 or block in blobs.values():
                raise ValueError(f"Invalid, empty, truncated or duplicate calibration for PCIe{domain}")
            blobs[f"cal-pci-000{domain}:01:00.0.bin"] = block

    output.mkdir(mode=0o700, exist_ok=False)
    for name, block in blobs.items():
        with (output / name).open("xb") as out:
            out.write(block)
        with (output / (name + ".sha256")).open("x", encoding="ascii") as out:
            out.write(hashlib.sha256(block).hexdigest() + "\n")


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("partition", type=Path, help="this unit's 0:ART backup (not a complete eMMC image)")
    parser.add_argument("new_directory", type=Path, help="new private directory for the three PCIe radios")
    args = parser.parse_args()
    try:
        extract(args.partition, args.new_directory)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    print("Extracted 3 radio calibrations. Keep these files private and use only on the source unit.")
