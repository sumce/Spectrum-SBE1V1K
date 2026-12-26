#!/usr/bin/env python3
"""Stage only the kernel modules used by the SBE1V1K, checking their complete graph."""
import os,sys,subprocess,re,hashlib
from pathlib import Path
def fail(message):
    sys.exit(message)
def need(val,message):
    if not val: fail(message)
cc=os.environ['CROSS_COMPILE']
k=Path(os.environ['K'])
m=Path(os.environ['MODULES'])
b=Path(os.environ['WIRELESS_WORK'])/'backports-6.18.67'
root=Path(sys.argv[1])
v=(k/'include/config/kernel.release').read_text().strip()
need(v=='6.12.122','wrong kernel '+v)
target=root/'lib/modules'/v
target.mkdir(exist_ok=True,parents=True)
def run(*args):
    return subprocess.check_output(args, text=True,env={**os.environ,'LC_ALL':'C'})
qt=m/'qca-nss-ppe'
sources=[m/'qca-ssdk/qca-ssdk.ko',qt/'drv/ppe_drv/qca-nss-ppe.ko',
         qt/'drv/ppe_rule/qca-nss-ppe-rule.ko',m/'qca-nss-dp/qca-nss-dp.ko',
         qt/'drv/ppe_vp/qca-nss-ppe-vp.ko',qt/'clients/vlan/qca-nss-ppe-vlan.ko',
         qt/'clients/bridge/qca-nss-ppe-bridge-mgr.ko',
         qt/'drv/ppe_ds/qca-nss-ppe-ds.ko',m/'qca-nss-sfe/qca-nss-sfe.ko',m/'qca-nss-ecm/ecm.ko']
sources.extend([k/p for p in ('crypto/cmac.ko','crypto/michael_mic.ko','drivers/bus/mhi/host/mhi.ko',
                              'net/qrtr/qrtr.ko','net/qrtr/qrtr-mhi.ko')])
sources.extend(b/p for p in ('compat/compat.ko','drivers/soc/qcom/qmi_helpers.ko','drivers/net/wireless/ath/ath.ko',
                              'drivers/net/wireless/ath/ath12k/ath12k.ko','net/mac80211/mac80211.ko','net/wireless/cfg80211.ko'))
norm=lambda x:x.replace('-','_')
name=lambda p:norm(p.name.split('.')[0])
exports={}
for path in [k,b,*sorted(m.glob('qca-*'))]:
    for line in (path/'Module.symvers').read_text().splitlines():
        sym,key=line.split()[1:3]
        key=name(Path(key))
        if key=='vmlinux' or key in set(map(name,sources)):
            need(sym not in exports or exports[sym]==key, f'duplicate export {sym}: {key} + {exports.get(sym)}')
            exports[sym]=key
def metadata(ko):
    mod=run(cc+'readelf','-p','.modinfo',ko)
    return dict(re.findall(r'\]\s+([a-zA-Z_]+)=([^\n]*)',mod))
deps={}; full=set(); magic=set(); sizes=[]
for src in sources:
    need(src.is_file(),str(src))
    dest=target/src.name
    # Kernel modules are ET_REL. Keep the symbol table, relocation and modinfo sections.
    subprocess.check_call([cc+'strip','--strip-debug','--remove-section=.comment','--remove-section=.note.gnu.build-id','-o',dest,src])
    dest.chmod(0o644)
    elt=run(cc+'readelf','-h',dest)
    need('AArch64' in elt and 'REL (Relocatable file)' in elt,elt)
    meta=metadata(dest)
    need(meta==metadata(src),'metadata changed '+src.name)
    n=meta.get('name','')
    need(n==name(src),f'{n} {src.name}')
    if n=='ath12k':
        need('ppe_ds:bool' in run(cc+'readelf','-p','.modinfo',dest),'ppe_ds unavailable')
    magic.add(meta['vermagic'].strip())
    deps[n]={norm(x) for x in meta['depends'].strip().split(',') if x}
    imports={l.split()[1] for l in run(cc+'nm','-u',dest).splitlines() if l.strip().startswith('U ')}
    need(not (imports-exports.keys()),f'unresolved in {n}: {imports-exports.keys()}')
    req={exports[i] for i in imports}-{'vmlinux',n}
    need(req<=deps[n],f'{n} missing module dependencies {req-deps[n]}')
    print(f'{dest.name:30} {len(imports):3} imports 0 unresolved, depends '+(','.join(sorted(deps[n])) or '-'))
    full.add(dest.name)
    sizes.append(dest.stat().st_size)
need(full=={f.name for f in target.glob('*.ko')} and len(full)==21,'unexpected module set')
need(len(magic)==1 and next(iter(magic)).startswith(v+' '),'bad vermagic '+str(magic))
seen=set()
def walk(n,trail):
    need(n in deps,'unsatisfied dependency '+n)
    need(n not in trail,'dependency cycle '+str(trail))
    if n not in seen:
        for x in deps[n]:walk(x,trail+[n])
        seen.add(n)
for n in deps:walk(n,[])
print('Checked',len(seen),'modules, bytes',sum(sizes),'vermagic',*magic)
