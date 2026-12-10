"""Package the versioned single-file release for identical GitHub/Nexus uploads."""
from pathlib import Path
import hashlib
import json
import re
import struct
import zipfile


def main():
    project = Path(__file__).resolve().parents[1]
    resource = (project / 'src/version.rc').read_text(encoding='utf-8')
    version = re.search(r'VALUE "ProductVersion", "([\d.]+)"', resource)[1]
    binary = project / 'build/release/tewdlss.addon64'
    data = binary.read_bytes()
    assert data[:2] == b'MZ', 'Not a Windows binary'
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    assert data[pe:pe + 4] == b'PE\0\0'
    assert struct.unpack_from('<H', data, pe + 4)[0] == 0x8664, 'Expected x64'
    forbidden = [
        'tewdlss_core.dll', 'tewcapture', 'tewbenchmark', 'tewdlss-memory.csv',
        'Capture three frames', 'Test: invert reported jitter', 'Development checks',
        'Memory diagnostic build', 'MEMORY STOP',
        'ucrtbased', 'vcruntime140d', 'msvcp140d',
    ]
    for marker in forbidden:
        for encoding in ('utf-8', 'utf-16-le'):
            assert marker.encode(encoding).lower() not in data.lower(), marker
    for marker in ('Enable hotkeys', 'Particle clarity', 'Extra jitter strength',
                   'Render scale', 'Version ' + version):
        assert marker.encode() in data, f'Missing release control: {marker}'
    files = {
        'tewdlss.addon64': binary,
        'INSTALL.txt': project / 'INSTALL.txt',
        'README.md': project / 'README.md',
        'RELEASE_NOTES.md': project / 'RELEASE_NOTES.md',
        'CHANGELOG.md': project / 'CHANGELOG.md',
        'LICENSE': project.parent / 'LICENSE',
    }
    out = project / 'build/release' / version
    out.mkdir(parents=True, exist_ok=True)
    archive = out / f'TEWDLSS-{version}.zip'
    # Stable ZIP metadata makes unchanged inputs produce identical uploads.
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED, compresslevel=9) as package:
        for name, path in files.items():
            item = zipfile.ZipInfo(name, (2026, 12, 10, 0, 0, 0))
            item.compress_type = zipfile.ZIP_DEFLATED
            item.external_attr = 0o100644 << 16
            package.writestr(item, path.read_bytes())
    with zipfile.ZipFile(archive) as package:
        assert package.testzip() is None
        assert set(package.namelist()) == set(files)
        for name, path in files.items():
            assert package.read(name) == path.read_bytes(), name
    standalone = out / 'tewdlss.addon64'
    standalone.write_bytes(data)
    artifacts = [archive, standalone]
    hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in artifacts}
    (out / 'SHA256SUMS.txt').write_text(
        ''.join(f'{digest} *{name}\n' for name, digest in hashes.items()), encoding='ascii')
    manifest = {
        'version': version, 'tag': f'evilwithin-v{version}',
        'publication_state': 'prepared, not published',
        'exact_release_gameplay_verified': False,
        'sha256': hashes, 'zip_entries': list(files),
        'nexus_page': 'https://www.nexusmods.com/theevilwithin/mods/76',
        'vendor_binaries_bundled': False,
    }
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(manifest, indent=2))
    print('Package:', archive)


if __name__ == '__main__':
    main()
