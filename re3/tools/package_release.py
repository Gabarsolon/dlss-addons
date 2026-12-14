"""Package the single-file release, the REFramework script and the user documentation."""
from pathlib import Path
import hashlib
import zipfile

project = Path(__file__).resolve().parents[1]
binary = project / 'build/release/re3dlaa.addon64'
data = binary.read_bytes()
for marker in ['re3dlaa_core.dll', 'F11 captures', 'Flip jitter sign', 'dx12_%llu', 'dump.play']:
    assert marker.encode() not in data and marker.encode("utf-16-le") not in data, marker
for runtime in [b'ucrtbased', b'vcruntime140d', b'msvcp140d']:
    assert runtime not in data.lower(), runtime

version = '0.2.0'
files = {
    're3dlaa.addon64': binary,
    'reframework/autorun/re3dlaa.lua': project / 'reframework/autorun/re3dlaa.lua',
    'INSTALL.txt': project / 'INSTALL.txt',
    'README.md': project / 'README.md',
    'LICENSE': project.parent / 'LICENSE',
}
out = project / 'build/release' / version
out.mkdir(exist_ok=True)
archive = out / f'RE3DLSS-{version}.zip'
with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as package:
    for name, path in files.items():
        package.write(path, name)
with zipfile.ZipFile(archive) as package:
    assert set(package.namelist()) == set(files)
    assert package.read('re3dlaa.addon64') == data
(out / 're3dlaa.addon64').write_bytes(data)
artifacts = [archive, out / 're3dlaa.addon64']
(out / 'SHA256SUMS.txt').write_text(
    ''.join(f'{hashlib.sha256(p.read_bytes()).hexdigest()} *{p.name}\n' for p in artifacts), encoding='ascii')
print(*artifacts, sep='\n')
