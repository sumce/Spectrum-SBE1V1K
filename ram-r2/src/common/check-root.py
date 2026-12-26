#!/usr/bin/env python3
import sys,re,os,subprocess,hashlib,stat
from pathlib import Path,PurePosixPath
R=Path(sys.argv[1])
def need(test,msg):
    if not test: sys.exit(str(msg))
def resolve(f):
    cur=[]
    todo=str(f).split('/')
    left=30
    while todo:
        head=todo.pop(0)
        if head in ('','.'):continue
        if head=='..':
            if cur:cur.pop()
            continue
        p=R.joinpath(*cur,head)
        if not p.is_symlink():cur.append(head);continue
        left-=1;need(left>0,('symlink loop',f))
        target=os.readlink(p)
        if target.startswith('/'):cur=[]
        todo=target.split('/')+todo
    return R.joinpath(*cur)
unresolved=[];elf=[];scripts=[];mods=[]
for f in R.rglob('*'):
    p=f.relative_to(R)
    if f.is_symlink():
        dest=resolve(p)
        if not (dest.exists() or str(dest.relative_to(R)).split('/')[0] in ['tmp','proc','sys','dev','run','overlay']):unresolved.append(p)
        continue
    if not f.is_file():continue
    need(f.name not in ('.sbe1v1k-ram-init','ART.bin','id_rsa','id_ed25519') and not f.name.startswith('cal-pci-') and f.suffix not in ['.pem.key','.key','.p12','.itb'],p)
    if f.suffix=='.ko':mods.append(f)
    with f.open('rb') as fh: s=fh.read(256)
    if s.startswith(b'\x7fELF'):
        need(s[4:6]==b'\x02\x01' and s[18:20]==b'\xb7\x00',('not ARM64',p))
        if s[16:18]!=b'\x01\x00':elf.append(f)
    elif s.startswith(b'#!') and f.stat().st_mode&0o111:
        interp=s.splitlines()[0][2:].strip().split()[0].decode('utf-8')
        need(resolve(interp).is_file(),(p,'missing interpreter',interp))
        scripts.append(p)
need(not unresolved,('Dangling symlinks',unresolved))
libs=set()
readelf=os.environ['CROSS_COMPILE']+'readelf'
data=subprocess.check_output([readelf,'-d','-l']+list(elf),text=True,env={**os.environ,'LC_ALL':'C'})
for lib in re.findall(r'Shared library: \[(.*?)\]',data):
    need(any(resolve(f'{p}/{lib}').is_file() for p in ['lib','usr/lib','usr/local/lib','usr/lib/ucode','lib/ucode']),('library',lib))
    libs.add(lib)
for interp in re.findall(r'Requesting program interpreter: (.*?)\]',data):
    need(resolve(interp).is_file(),('missing linker',interp))
for f in ['init','bin/sh','sbin/init','sbin/procd','sbin/ip','sbin/kmodloader','sbin/uci','sbin/modprobe','sbin/switch_root','sbin/netifd','usr/sbin/uhttpd','usr/sbin/dropbear','usr/sbin/wpad','usr/sbin/iw','usr/sbin/ethtool','usr/bin/iperf3','usr/bin/sha256sum','etc/rc.d/S10boot','etc/rc.d/S11sbe1v1k','etc/rc.d/S20network','etc/rc.d/S50uhttpd','sbin/fw4','usr/sbin/nft','usr/sbin/sbe1v1k-wifi','usr/sbin/sbe1v1k-status','usr/sbin/sbe1v1k-ppe','usr/sbin/sbe1v1k-sample-ds','usr/sbin/sbe1v1k-caldata','www/cgi-bin/luci']:
    obj=resolve(f)
    need(obj.is_file() and obj.stat().st_mode&0o111,('missing executable',f))
need('qualcommbe/ipq95xx' in (R/'etc/openwrt_release').read_text(),'wrong target')
need(not any('ipq807x' in f.read_text() for f in (R/'etc/apk/repositories.d').glob('*')),'incompatible feed')
need(not list((R/'etc/modules.d').iterdir()),'unexpected autoload')
need((R/'etc/ath12k.manual-load').read_text().strip()=='ath12k ppe_ds=0','ath12k is not held')
need(not (R/'etc/config/wireless').exists(),'unexpected AP configuration')
for f,h in [('firmware-2.bin','5115c1c1e91278f0c50dcf2bbdacf9ba666cd5e99d225005c4d462d234deebfc'),('board-2.bin','57ef9bfb61a00bbf5d1d7e4ea7703ee06cdc451b2264f6007cae7c3d8a17fac5')]:
    need(hashlib.sha256((R/'lib/firmware/ath12k/QCN9274/hw2.0'/f).read_bytes()).hexdigest()==h,'firmware verification failed '+f)
if '--dry' not in sys.argv: need(len(mods)==21,'kernel modules missing')
print('PASS',len(elf),'ARM64 user ELF,',len(libs),'dynamic dependencies,',len(scripts),'scripts,',len(mods),'modules, boot links, radio and board files. No unit calibration included.')
