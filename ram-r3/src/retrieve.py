import os, pathlib as pl,json,subprocess as sp,concurrent.futures, re
existing={p['name']+'-'+p['version']+'.apk' for p in json.load(open('original.json'))}
def grab(item):
 p=pl.Path(item)
 if p.name in existing or p.is_file():return
 assert p.parent.resolve().parent==pl.Path('cache').resolve() and re.fullmatch(r'[a-zA-Z0-9._~+-]+\.apk',p.name)
 url=(p.parent/'url').read_text().strip()+'/'+p.name
 tmp=str(p)+'.part'
 sp.run(['curl','-fsSL','--retry','3','--max-time','50',url,'-o',tmp],check=True)
 os.rename(tmp,p)
with concurrent.futures.ThreadPoolExecutor(max_workers=6) as ex:
 list(ex.map(grab,open('requests.txt').read().splitlines()))
