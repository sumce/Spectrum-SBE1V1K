#!/usr/bin/env python3
"""Check that the four browsable source files match the OpenWrt patch byte for byte."""
from pathlib import Path
import sys

kit = Path(__file__).resolve().parents[1]
sections = (kit / "patches/999-sbe1v1k-ath12k-ppe-ds.patch").read_bytes().split(b"\ndiff --git ")
for name in ("ppe_ds.c","ppe_ds.h","qsdk_ds.c","qsdk_ds.h"):
    src = kit / "ath12k" / name
    key = ("a/drivers/net/wireless/ath/ath12k/" + name + " ").encode()
    section, = [s for s in sections if s.startswith(key)]
    if b"\n--- /dev/null\n" not in section:
        sys.exit("New file not found in patch: "+name)
    data = b"".join(l[1:] for l in (section.split(b"\n@@ ",1)[1]+b"\n").splitlines(True) if l.startswith(b"+"))
    if data != src.read_bytes():
        sys.exit("Client patch mismatch: "+name)
    print("PASS", name)
