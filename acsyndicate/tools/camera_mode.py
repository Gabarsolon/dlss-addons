"""Select an experimental development camera path without menu interaction."""
import argparse
import os
from pathlib import Path
import sys
import time

MODES = {'original': 0, 'inverse': 1, 'projection': 2, 'projection-legacy-shadows': 3}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=MODES)
    parser.add_argument('--game-dir', type=Path, default=Path(os.environ.get('ACS_DIR', '.')))
    args = parser.parse_args()
    folder = args.game_dir.resolve()
    log = folder / 'acsdlss.log'
    if not log.is_file():
        parser.error('Game log not found.')
    request = folder / 'run_camera_mode'
    offset = log.stat().st_size
    number = MODES[args.mode]
    with request.open('x', encoding='ascii') as stream:
        stream.write(str(number))
    pending = ''
    try:
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            with log.open('rb') as stream:
                stream.seek(offset)
                data = stream.read()
                offset = stream.tell()
            pending += data.decode(errors='replace')
            lines = pending.split('\n')
            pending = lines.pop()
            for line in lines:
                if line.startswith('camera command:'):
                    print(line.rstrip(), flush=True)
                    if line.startswith(f'camera command: settled {number}'):
                        return 0
                    if line.startswith('camera command: rejected'):
                        return 1
            time.sleep(0.25)
        print('Camera mode did not settle in 60 seconds; check gameplay and the log.', file=sys.stderr)
        return 1
    finally:
        request.unlink(missing_ok=True)


if __name__ == '__main__':
    raise SystemExit(main())
