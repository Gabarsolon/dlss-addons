"""Select a preset through the development core, without opening an overlay."""
import argparse
import os
from pathlib import Path
import sys
import time

PRESETS = {'dlaa': 1, 'quality': 2, 'balanced': 3, 'performance': 4, 'ultra': 5}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('preset', choices=PRESETS)
    parser.add_argument('--game-dir', type=Path, default=Path(os.environ.get('ACS_DIR', '.')))
    args = parser.parse_args()
    folder = args.game_dir.resolve()
    log = folder / 'acsdlss.log'
    if not log.is_file():
        parser.error('No game log found; start the development build first.')
    request = folder / 'run_preset'
    if request.exists():
        parser.error('A preset request is already pending.')
    offset = log.stat().st_size
    number = PRESETS[args.preset]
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
                if line.startswith('preset command:'):
                    print(line.rstrip(), flush=True)
                    if line.startswith(f'preset command: settled {number},'):
                        return 0
                    if line.startswith('preset command: rejected'):
                        return 1
            time.sleep(0.25)
        print('Preset did not settle within 60 seconds; check focus, active tests and the game log.', file=sys.stderr)
        return 1
    finally:
        request.unlink(missing_ok=True)


if __name__ == '__main__':
    raise SystemExit(main())
