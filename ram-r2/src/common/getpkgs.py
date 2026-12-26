from pathlib import Path
import re,os,subprocess,concurrent.futures
lookup={}
for d in sorted(Path('cache').glob('repo*')):
 idx=subprocess.check_output([os.environ['APK'],'--keys-dir',os.path.abspath('ib/keys'),'--no-network','adbdump',d/'packages.adb'],text=True)
 for n,v in re.findall('  - name: (.*)\n    version: (.*)\n',idx):lookup.setdefault((n,v),[]).append(d)
needed=re.findall(r'Installing (\S+) \(([^)]+)\)',Path('solve.log').read_text())
def get(nv):
 name,version=nv
 for d in lookup[nv]:
  path=d/f'{name}-{version}.apk'
  if path.exists() and path.stat().st_size:continue
  url=(d/'url').read_text().strip()+'/'+path.name
  if subprocess.call(['curl','-sfSL','--retry','2','--max-time','50',url,'-o',str(path)+'.part'])==0:
   Path(str(path)+'.part').rename(path)
  else:print('Error:',url,flush=True)
print(len(needed),'packages',len(lookup),'in indexes',flush=True)
with concurrent.futures.ThreadPoolExecutor(max_workers=8) as e:list(e.map(get,needed))
