"""Package without deploy, or overwriting any earlier archive."""
import hashlib,json,shutil,subprocess,sys,zipfile
from pathlib import Path
r=Path(__file__).resolve().parents[1]; build=r/'build-dpatch2';stage=r/'dist-dpatch18';archive=r/'iv-coop-0.9.1-DPatch-18.zip'
assert not archive.exists() and not stage.exists()
cache=(build/'CMakeCache.txt').read_text();assert 'IVCOOP_DEPLOY:BOOL=OFF' in cache and 'IVCOOP_VERSION_SUFFIX:STRING= + DPatch 18' in cache
assert 'kProtocolVersion = 20;' in (r/'src/net/protocol.h').read_text()
old=json.loads((r/'dpatch17-release-verification.json').read_text());previous=old['older_releases_verified']|{Path(old['archive']['path']).name:old['archive']['sha256']}
for name,h in previous.items():assert hashlib.sha256((r/name).read_bytes()).hexdigest()==h,name
for sub,ext in [('plugins','asi'),('symbols','pdb')]:
 (stage/sub).mkdir(parents=True);shutil.copy2(build/'RelWithDebInfo'/('iv-coop.'+ext),stage/sub)
shutil.copytree(r/'dist-dpatch17/THIRD_PARTY',stage/'THIRD_PARTY');shutil.copy2(r/'docs/dpatch18-ru.md',stage/'README_RU.md')
def verify(*args):return json.loads(subprocess.check_output([sys.executable,str(r/'tools/verify_dpatch2.py'),str(stage),*map(str,args),'--version','0.9.1 + DPatch 18','--protocol','20']))
(stage/'SHA256.json').write_text(json.dumps(verify(),indent=2)+'\n')
with zipfile.ZipFile(archive,'x',zipfile.ZIP_DEFLATED) as z:
 for p in sorted(stage.rglob('*')):
  if p.is_file():z.write(p,p.relative_to(stage))
report=verify(archive);report.update(older_releases_verified=previous,two_pc_runtime_verified=False)
(r/'dpatch18-release-verification.json').write_text(json.dumps(report,indent=2)+'\n');print(report['archive'])
Path(str(archive)+'.sha256').write_text(report['archive']['sha256']+'  '+archive.name+'\n')
