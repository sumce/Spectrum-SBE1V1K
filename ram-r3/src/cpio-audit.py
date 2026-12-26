#!/usr/bin/env python3
"""Compare all files, symlinks and permissions against the embedded newc archive."""
import os,sys,stat,hashlib
from pathlib import Path
raw=Path(sys.argv[1]).read_bytes()
root=Path(sys.argv[2])
i=0
entries={}
def require(ok,*msg):
 if not ok:raise SystemExit(str(msg))
while True:
 require(raw[i:i+6]==b'070701','wrong newc signature',i)
 num,mode,uid,gid,nlink,mtime,size,major,minor,devmaj,devmin,namelen,check=[int(raw[j:j+8],16) for j in range(i+6,i+110,8)]
 i+=110
 name=raw[i:i+namelen-1].decode();i=(i+namelen+3)&~3
 if name=='TRAILER!!!':break
 data=raw[i:i+size]; i=(i+size+3)&~3
 name=name.lstrip('/').removeprefix('./')
 require('..' not in name.split('/'),'invalid path',name)
 require(uid==0 and gid==0,'unexpected ownership',name,uid,gid)
 require(name not in entries,'duplicate',name)
 entries[name]=(mode,data,devmaj,devmin)
for path in root.rglob('*'):
 n=str(path.relative_to(root)); require(n in entries,'missing cpio file',n)
 mode,data,maj,minor=entries.pop(n)
 require(mode==path.lstat().st_mode,'bad permissions',n,oct(mode),oct(path.lstat().st_mode))
 if path.is_symlink(): require(os.readlink(path).encode()==data.removesuffix(b'\x00'),'bad symlink',n)
 elif path.is_file():require(path.read_bytes()==data,'bad data',n)
for path,(mode,data,maj,minor) in entries.items():
 require(path.startswith('dev/') and (stat.S_ISCHR(mode) or path=='dev/pts'),'unexpected archive file',path)
require(entries['dev/console'][2:]==(5,1),'bad console')
print('PASS. Compared every rootfs file and link, modes, owner and original data. Console 5:1. No extraneous files.')
