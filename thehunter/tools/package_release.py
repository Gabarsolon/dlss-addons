"""Package only the single-file release and its user documentation."""
from pathlib import Path
import hashlib
import json
import zipfile
import pefile

project = Path(__file__).resolve().parents[1]
binary = project / 'build/release/hunterdlss.addon64'
data = binary.read_bytes()
pe = pefile.PE(data=data)
imports = [e.dll.decode() for e in pe.DIRECTORY_ENTRY_IMPORT]
assert not any('ucrtbased' in s.lower() or s.lower().startswith(('msvcp140d','vcruntime140d')) for s in imports), imports
for marker in ['hunter_get_core_api','hunterdlss_core.dll','manual-F11','Capture diagnostic frames','Development core:','huntercapture']:
    assert marker.encode() not in data and marker.encode('utf-16le') not in data, marker
exports = {x.name.decode() for x in pe.DIRECTORY_ENTRY_EXPORT.symbols if x.name}
assert exports == {'NAME','DESCRIPTION'}, exports
version = pe.VS_FIXEDFILEINFO[0]
release_version = '1.0.1'
assert (version.FileVersionMS,version.FileVersionLS) == (0x10000,0x10000)
out = project / 'build/release' / release_version
out.mkdir(exist_ok=True)
files = {'hunterdlss.addon64':binary}
files.update({name:project/name for name in ['INSTALL.txt','README.md','CHANGELOG.md','NOTICE.txt']})
files['LICENSE'] = project.parent / 'LICENSE'
archive = out / f'theHunterDLSS-{release_version}.zip'
with zipfile.ZipFile(archive,'w',compression=zipfile.ZIP_DEFLATED,compresslevel=9) as package:
    for name,path in files.items(): package.write(path,name)
with zipfile.ZipFile(archive) as package:
    assert set(package.namelist()) == set(files)
    assert package.read('hunterdlss.addon64') == data
(out / 'hunterdlss.addon64').write_bytes(data)
artifacts = [archive,out/'hunterdlss.addon64']
(out / 'SHA256SUMS.txt').write_text(''.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()} *{p.name}\n' for p in artifacts),encoding='ascii')
print(json.dumps({'artifacts':[str(p) for p in artifacts], 'archive_files':list(files), 'imports':imports},indent=2))
