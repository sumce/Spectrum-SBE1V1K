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
import json
for f in ['init','bin/sh','sbin/init','sbin/procd','sbin/ip','sbin/kmodloader','sbin/uci','sbin/modprobe',
          'etc/rc.d/S10boot','etc/rc.d/S19firewall','etc/rc.d/S19dropbear','etc/rc.d/S19dnsmasq',
          'etc/rc.d/S20network','etc/rc.d/S50uhttpd','etc/rc.d/S98sbe-late','sbin/fw4','usr/sbin/nft',
          'usr/sbin/sbe-status','usr/libexec/sbe-ready','usr/libexec/sbe-radio','www/cgi-bin/luci',
          'usr/sbin/dropbear','usr/sbin/dnsmasq','usr/sbin/wpad','usr/bin/iperf3','bin/pidof','usr/bin/logger']:
    obj=resolve(f)
    need(obj.is_file() and obj.stat().st_mode&0o111,('not executable',f))
def require(f,*tokens):
    s=(R/f).read_text()
    for t in tokens:need(t in s,(f,'missing',t))
require('etc/config/network',"'192.168.8.1/24'","'br-lan'","'lan1'","'lan2'","'lan3'","'wan'")
require('etc/config/firewall',"flow_offloading '1'","flow_offloading_hw '1'")
require('etc/config/dhcp','config dhcp lan','option start\t100','option limit\t150','dhcpv4\tserver')
require('etc/config/luci',"lang 'zh_cn'")
require('lib/preinit/00_preinit.conf','192.168.8.1','192.168.8.255')
require('init','export INITRAMFS=1','mount -t tmpfs','exec switch_root')
require('etc/board.d/02_network','askey,sbe1v1k','lan1 lan2 lan3')
require('etc/hotplug.d/firmware/11-ath12k-caldata','0:ART','0x58800','0x8a800','0xbc800','0x2d000')
for f in ('sbin/sysupgrade','sbin/mount_root','sbin/factoryreset'):require(f,'exit 1','Storage operations disabled.')
for f in ('usr/share/luci/menu.d/sbe-status.json','usr/share/rpcd/acl.d/sbe-status.json'):
    json.loads((R/f).read_text())
for f in ('etc/init.d/sbe-late','usr/sbin/sbe-status','usr/libexec/sbe-ready','usr/libexec/sbe-radio'):
    subprocess.run(['sh','-n',str(R/f)],check=True)
need(not (R/'etc/config/wireless').exists() and not (R/'etc/board.d/05_fw_defaults').exists(),'Unexpected AP configuration')
need(not list(R.rglob('*host_key')),'private key')
need(not (R/'usr/sbin/fw_setenv').exists(),'boot env writer in image')
need(all((R/f).is_dir() and (R/f).stat().st_mode&1 for f in ('etc','usr','usr/lib','www','etc/rc.d','usr/sbin','usr/share')),'private system directory')
need(not list(R.rglob('*.apk')),'APK leaked')
need(b'WLAN.WBE.1.6-01270' in (R/'lib/firmware/ath12k/QCN9274/hw2.0/firmware-2.bin').read_bytes(),'firmware build mismatch')
bdf=(R/'lib/firmware/ath12k/QCN9274/hw2.0/board-2.bin').read_bytes()
for variant in (1,2,4):need(f'Askey-SBE1V1K_{variant}'.encode() in bdf,variant)
for file in (R/'etc/modules-boot.d').iterdir():need(file.is_file(),str(file))
if '--prepare-only' not in sys.argv:
    need(len(mods)==14,'expected 14 modules, got '+str(len(mods)))
    for m in mods:need(m.parent.name=='6.18.66' and b'vermagic=6.18.66 ' in m.read_bytes(),('wrong kernel',m.name))
print('PASS',len(elf),'AArch64 user ELF files,',len(libs),'linked libraries,',len(scripts),'scripts,',len(mods),'modules. Board, calibration rules, services, firewall and DHCP present.')
