#!/usr/bin/env python3
"""Validate this exact kernel + backports module set. Never load anything."""
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys

base = Path(__file__).resolve().parent
kernel = Path(os.environ['K'])
back = base/'backports-7.2'
prefix = os.environ.get('CROSS_COMPILE', 'aarch64-openwrt-linux-musl-')
def command(name, *args):
    return subprocess.check_output([prefix+name, *args], text=True)
def require(condition, reason):
    if not condition:
        sys.exit(reason)
modules = {p.stem:p for p in back.rglob('*.ko')}
required = set('compat cfg80211 mac80211 ath qmi_helpers ath12k ath12k_wifi7'.split())
require(set(modules)==required, f'Unexpected module set {sorted(modules)}')
expected = set('available peer_add peer_del refill_ready register start stop sync unregister vp_alloc vp_alloc_own vp_free vp_route'.split())
expected = {'qcom_ppe_ds_'+s for s in expected}
v = (kernel/'include/config/kernel.release').read_text().strip()
require(v == '6.18.66', f'Unexpected kernel release {v!r}')
exports = {}
for f in [kernel/'Module.symvers', back/'Module.symvers']:
    for line in f.read_text().splitlines():
        fields = line.split()
        require(len(fields)>=4, 'Malformed symbol row in '+str(f))
        name, origin = fields[1:3]
        require(name not in exports, 'Duplicate export: '+name)
        exports[name] = Path(origin).name.replace('-','_')
for name in expected:
    require(exports.get(name)=='qcom_ppe', f'{name} provider is {exports.get(name)}')
for module,ko in sorted(modules.items()):
    require('AArch64' in command('readelf','-h',ko), 'Wrong architecture: '+module)
    info = command('readelf','-p','.modinfo',ko)
    require('vermagic='+v+' ' in info,'Unexpected vermagic: '+module)
    depends = re.search(r'\bdepends=([a-zA-Z0-9_,-]*)',info)
    require(depends is not None,'Missing depends: '+module)
    deps = set(depends[1].replace('-','_').split(','))-{''}
    unresolved={row.split()[-1] for row in command('nm','-u',ko).splitlines() if row.strip().startswith('U ')}
    missing = unresolved-exports.keys()
    require(not missing, f'{module} unresolved: {sorted(missing)}')
    providers = {exports[o] for o in unresolved}-{'vmlinux',module}
    require(not providers-deps, f'{module} unresolved dependencies: {sorted(providers-deps)}')
    if module=='ath12k_wifi7':
        used = {s for s in unresolved if s.startswith('qcom_ppe_ds_')}
        require(used==expected,f'DS imports differ: {sorted(used^expected)}')
        require('qcom_ppe' in deps,'No hard dependency on qcom-ppe')
        require('d00001109' in info, 'No QCN9274 PCI ID')
        require(b'ppe_ds_band' in ko.read_bytes(), 'No ppe_ds_band param')
        print(f'{module} imports {len(used)} native DS functions from qcom-ppe')
    print(f'{module}.ko  imports={len(unresolved)}  depends={",".join(sorted(deps)) or "(built-in only)"}  sha256={hashlib.sha256(ko.read_bytes()).hexdigest()}')
print('PASS: seven modules linked to Linux '+v+', exported symbols and DS provider checked.')
