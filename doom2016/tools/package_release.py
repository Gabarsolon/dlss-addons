"""Package the versioned single-file release."""
from pathlib import Path
import hashlib
import json
import re
import struct
import zipfile


def main():
    project = Path(__file__).resolve().parents[1]
    header = (project / 'src/version.h').read_text(encoding='utf-8')
    version = re.search(r'#define D16_VERSION "([\d.]+)"', header)[1]
    binary = project / 'build/release/doomdlss.addon64'
    data = binary.read_bytes()
    assert data[:2] == b'MZ', 'Not a Windows binary'
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    assert data[pe:pe + 4] == b'PE\0\0'
    assert struct.unpack_from('<H', data, pe + 4)[0] == 0x8664, 'Expected x64'
    forbidden = [
        'doomdlss_core.dll', 'doomdlss_capture', 'doomdlss_loaded', 'DOOMDLSS_CAPTURE_FRAME', 'Development core',
        'Test: invert reported jitter', 'Capture frame', 'Capture one frame', 'List engine variables', 'GPU profile',
        'deprecated', 'vkNegotiateLoaderLayerInterfaceVersion', 'ucrtbased', 'vcruntime140d', 'msvcp140d',
    ]
    for marker in forbidden:
        for encoding in ('utf-8', 'utf-16-le'):
            assert marker.encode(encoding).lower() not in data.lower(), marker
    for marker in ('Enable hotkeys', 'DLSS model', 'Sharpness', 'Supersampled edges', 'Renderer: OpenGL',
                   'Version ' + version):
        assert marker.encode() in data, f'Missing release control: {marker}'
    files = {
        'doomdlss.addon64': binary,
        'INSTALL.txt': project / 'INSTALL.txt',
        'README.md': project / 'README.md',
        'RELEASE_NOTES.md': project / 'RELEASE_NOTES.md',
        'CHANGELOG.md': project / 'CHANGELOG.md',
        'LICENSE': project.parent / 'LICENSE',
        'THIRD-PARTY-NOTICES.txt': project / 'THIRD-PARTY-NOTICES.txt',
    }
    out = project / 'build/release' / version
    out.mkdir(parents=True, exist_ok=True)
    archive = out / f'DOOMDLSS-{version}.zip'
    # Stable ZIP metadata makes unchanged inputs produce identical uploads.
    with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED, compresslevel=9) as package:
        for name, path in files.items():
            item = zipfile.ZipInfo(name, (2026, 12, 31, 0, 0, 0))
            item.compress_type = zipfile.ZIP_DEFLATED
            item.external_attr = 0o100644 << 16
            package.writestr(item, path.read_bytes())
    with zipfile.ZipFile(archive) as package:
        assert package.testzip() is None
        assert set(package.namelist()) == set(files)
        for name, path in files.items():
            assert package.read(name) == path.read_bytes(), name
    standalone = out / 'doomdlss.addon64'
    standalone.write_bytes(data)
    artifacts = [archive, standalone]
    hashes = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in artifacts}
    (out / 'SHA256SUMS.txt').write_text(
        ''.join(f'{digest} *{name}\n' for name, digest in hashes.items()), encoding='ascii')
    manifest = {
        'version': version, 'tag': f'doom2016-v{version}',
        'publication_state': 'prepared, not published',
        'exact_release_gameplay_verified': False,
        'sha256': hashes, 'zip_entries': list(files),
        'vendor_binaries_bundled': [],
    }
    (out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(manifest, indent=2))
    print('Package:', archive)


if __name__ == '__main__':
    main()
