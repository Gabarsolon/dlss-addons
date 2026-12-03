"""Reject nonportable Windows runtimes in Watch Dogs release add-ons/ZIPs.

Developer dependency: python -m pip install pefile
Usage: python tools/check-release-imports.py path-to-addon-or-zip [...]
"""
import argparse
from pathlib import Path
import re
import zipfile

import pefile


def inspect(data, label):
    pe = pefile.PE(data=data)
    imports = [entry.dll.decode('ascii') for kind in
               ('DIRECTORY_ENTRY_IMPORT', 'DIRECTORY_ENTRY_DELAY_IMPORT')
               for entry in getattr(pe, kind, [])]
    bad = [name for name in imports if
           re.fullmatch(r'(?:msvcp\d+(?:_\w+)?d|vcruntime\d+(?:_\d+)?d|ucrtbased)\.dll', name, re.I)
           or name.lower().startswith('clang_rt.asan')]
    print(f'{label}: ' + (f'FAIL: {", ".join(bad)}' if bad else 'PASS'))
    return bool(bad)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('paths', nargs='+', type=Path)
    args = parser.parse_args()
    failed = False
    for path in args.paths:
        if path.suffix.lower() == '.zip':
            with zipfile.ZipFile(path) as archive:
                names = [name for name in archive.namelist() if name.lower().endswith('.addon64')]
                if not names:
                    parser.error(f'No .addon64 found in {path}')
                for name in names:
                    failed |= inspect(archive.read(name), f'{path.name}/{name}')
        else:
            failed |= inspect(path.read_bytes(), str(path))
    return int(failed)


if __name__ == '__main__':
    raise SystemExit(main())
