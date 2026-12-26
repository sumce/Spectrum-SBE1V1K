"""Read the two exact APKv3s selected from a verified local releases/25.12.7/base index."""
from pathlib import Path
import hashlib,zlib,struct,subprocess,re,sys
apk=sys.argv[1]
index=Path('src/packages.adb')
run=[apk,'--keys-dir',str(Path('keys').absolute()),'--no-network']
subprocess.run(run+['verify',str(index)],check=True)
idx=subprocess.check_output(run+['adbdump',str(index)],text=True)
for package,version,folder,names in [
 ('ath12k-firmware-qcn9274','20261019-r3','ath12k/QCN9274/hw2.0',('firmware-2.bin','Notice.txt')),
 ('wireless-regdb','2026.09.03-r1','',('regulatory.db',))
]:
 p=Path('verified')/(package+'-'+version+'.apk')
 indexdigest=re.search(r"  - name: "+re.escape(package)+r"\n    version: "+re.escape(version)+r"\n    hashes: ([0-9a-f]{64})\n",idx).group(1)
 raw=zlib.decompress(p.read_bytes()[4:],-15)
 assert raw[:8]==b'ADB.pckg'
 mlen=struct.unpack_from('<I',raw,8)[0]
 assert hashlib.sha256(raw[12:mlen+8]).hexdigest()==indexdigest
 print('Verified signed index metadata:',p.name,indexdigest)
 meta=subprocess.check_output(run+['adbdump',str(p)],text=True)
 payload={}
 i=8
 while i<len(raw):
  h=struct.unpack_from('<I',raw,i)[0];sz=h & ((1<<30)-1)
  assert 4 <= sz <= len(raw)-i
  if h>>30==2:
   data=raw[i+12:i+sz]
   digest=hashlib.sha256(data).hexdigest()
   assert 'hash: '+digest in meta
   payload[digest]=data
  i+=(sz+7)&~7
 for name in names:
  digest=re.search(r'      - name: '+re.escape(name)+r'\n.*?        hash: ([0-9a-f]{64})',meta,re.S).group(1)
  dest=Path('root/lib/firmware')/folder/name
  dest.write_bytes(payload[digest])
  print('Verified file',digest,dest)
