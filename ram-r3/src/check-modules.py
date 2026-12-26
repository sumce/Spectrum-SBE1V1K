#!/usr/bin/env python3
"""Audit the actual stripped modules, including provider/consumer dependencies."""
import os, re, sys, subprocess
from pathlib import Path
K = Path(os.environ['K'])
B = Path(os.environ.get('WIFI', Path.cwd().parent / 'r3-wifi')) / 'backports-7.2'
mods = {f.stem.replace('-','_'):f for f in Path('rootfs/lib/modules/6.18.66').glob('*.ko')}
exports = {}
for tbl in [K/'Module.symvers',B/'Module.symvers']:
    for row in tbl.read_text().splitlines():
        s, provider = row.split()[1:3]
        assert s not in exports, ('duplicate export',s)
        exports[s] = Path(provider).name.replace('-','_')
def run(*args):
    return subprocess.check_output([os.environ['CROSS_COMPILE']+args[0],*args[1:]],text=True)
refs={}
for name, obj in sorted(mods.items()):
    meta = run('readelf','-p','.modinfo',obj)
    assert 'vermagic=6.18.66 ' in meta,name
    assert 'AArch64' in run('readelf','-h',obj),name
    deps = set(re.search(r'\bdepends=([A-Za-z0-9_,-]*)',meta)[1].replace('-','_').split(','))-{''}
    assert deps <= mods.keys(),(name,'unpackaged providers',deps-mods.keys())
    refs[name] = {l.split()[-1] for l in run('nm','-u',obj).splitlines() if l.strip().startswith('U ')}
    missing = refs[name]-exports.keys()
    assert not missing,(name,sorted(missing))
    implicit = {exports[s] for s in refs[name]}-deps-{'vmlinux',name}
    assert not implicit,(name,'missing dependencies',implicit)
    print(name,len(refs[name]),'imports, needs',','.join(sorted(deps)) or 'kernel only')
for f in Path('rootfs/etc/modules.d').iterdir():
    for mod in f.read_text().split():
        assert mod.replace('-','_') in mods,('bad autoload',mod)
ds=sorted(s for s in refs['ath12k_wifi7'] if s.startswith('qcom_ppe_ds_'))
assert len(ds)==13 and all(exports[s]=='qcom_ppe' for s in ds),ds
print('PASS:',len(mods),'modules,',sum(map(len,refs.values())),'strong imports resolved;',len(ds),'DS calls:',*ds)
