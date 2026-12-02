"""Extract only the x64 runtime from ReShade's self-extracting ZIP installer."""
from pathlib import Path
import sys
import zipfile

with zipfile.ZipFile(sys.argv[1]) as archive:
    data = archive.read('ReShade64.dll')
    if not data.startswith(b'MZ'):
        raise ValueError('The selected installer has no valid x64 runtime')
    Path(sys.argv[2]).write_bytes(data)
