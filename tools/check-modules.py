#!/usr/bin/env python3
"""Check Kbuild products for the supplied build tree. Does not load modules."""
import hashlib, os, pathlib, subprocess, sys
P = pathlib.Path
kernel = P(os.environ['LINUX'])
base = P(os.environ['MODULES'])
cc = os.environ['CROSS_COMPILE']
ds = sys.argv[1] == '1'
ppe = base / 'qca-nss-ppe'
expected = [base/'qca-ssdk/qca-ssdk.ko', ppe/'drv/ppe_drv/qca-nss-ppe.ko',
            ppe/'drv/ppe_rule/qca-nss-ppe-rule.ko', base/'qca-nss-dp/qca-nss-dp.ko',
            ppe/'drv/ppe_vp/qca-nss-ppe-vp.ko', ppe/'clients/vlan/qca-nss-ppe-vlan.ko',
            ppe/'clients/bridge/qca-nss-ppe-bridge-mgr.ko',
            base/'qca-nss-sfe/qca-nss-sfe.ko', base/'qca-nss-ecm/ecm.ko']
if ds:
    expected.append(ppe/'drv/ppe_ds/qca-nss-ppe-ds.ko')
def read(*args):
    return subprocess.check_output(args, text=True, env={**os.environ,'LC_ALL':'C'})
def shasum(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()
def require(cond, msg):
    if not cond:
        raise SystemExit(msg)
def exports(p):
    return {line.split()[1] for line in p.read_text().splitlines() if line.strip()}
syms = exports(kernel/'Module.symvers')
for path in base.glob('qca-*/Module.symvers'):
    syms.update(exports(path))
print('PPE_DS =',int(ds))
print('Compiler =',read(cc+'gcc','-dumpfullversion').strip())
print('Kernel config SHA256 =', shasum(kernel/'.config'))
print('Kernel Module.symvers SHA256 =', shasum(kernel/'Module.symvers'))
print('Built vmlinux SHA256 =', shasum(kernel/'vmlinux'))
magic = set()
for p in expected:
    h = read(cc+'readelf','-h',p)
    require('AArch64' in h and 'ELF64' in h, f'Wrong machine {p}')
    tags = read(cc+'readelf','-p','.modinfo',p)
    v = next(s.split('vermagic=')[1].strip() for s in tags.splitlines() if 'vermagic=' in s)
    magic.add(v)
    require(v.startswith('6.12.122 '), v)
    dep = next(s.split('depends=')[1].strip() for s in tags.splitlines() if 'depends=' in s)
    imports = {s.strip().split()[1] for s in read(cc+'nm','-u',p).splitlines() if s.strip().startswith('U ')}
    require(not imports-syms, f'{p.name}: unresolved {sorted(imports-syms)}')
    if p.name == 'ecm.ko':
        require({'ppe_drv_v4_create','ppe_drv_v6_create','sfe_ipv4_tx','sfe_ipv6_tx','qca_ecm_ct_chain','qca_ecm_neigh_chain'} <= imports,'ECM entry points missing')
    if p.name == 'qca-nss-ppe-ds.ko':
        require('nss_dp_ppeds_get_ops' in imports,'No PPEDS call in DS client')
    print(f'{p.name:30} ARM64  imports {len(imports):3}  unresolved 0  depends {dep or "-"}')
    print(f'  sha256 {shasum(p)}')
require(len(magic)==1,'Mismatching module versions')
print('vermagic =', magic.pop())
print(f'PASS  {len(expected)} modules, static checks only')
