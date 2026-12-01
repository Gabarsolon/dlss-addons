"""Capture matched post-effects scene frames directly, before the HUD blend."""
import argparse
import os
from pathlib import Path
import re
import sys
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('label')
    parser.add_argument('--frames', type=int, default=24, choices=range(3, 65), metavar='3..64')
    parser.add_argument('--game-dir', type=Path, default=Path(os.environ.get('ACS_DIR', '.')))
    parser.add_argument('--original-shadows', action='store_true', help='Capture the original correction path for comparison.')
    parser.add_argument('--hud', action='store_true', help='SR only: capture final scene with UI and the resolved HUD layer.')
    parser.add_argument('--shadow', action='store_true', help='SR only: also capture the sun-shadow mask.')
    parser.add_argument('--pan', type=int, default=0, choices=range(-2, 3),
                        help='Mouse counts per captured frame; automatically reverses the input afterward.')
    args = parser.parse_args()
    if not re.fullmatch(r'[A-Za-z0-9_-]{1,40}', args.label):
        parser.error('Use a label of 1..40 letters, digits, underscores or hyphens.')
    folder = args.game_dir.resolve()
    log = folder / 'acsdlss.log'
    if not log.is_file():
        parser.error('Game log not found.')
    if any((folder / 'capture').glob(f'*_picture_{args.label}.bin')):
        parser.error('This capture label already exists; use a new label.')
    request = folder / 'run_picture'
    offset = log.stat().st_size
    with request.open('x', encoding='ascii') as stream:
        flags = int(args.hud) | (int(args.shadow) << 1)
        stream.write(f'{args.label} {args.frames} {int(args.original_shadows)} {args.pan} {flags}')
    pending = ''
    try:
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            with log.open('rb') as stream:
                stream.seek(offset)
                data = stream.read()
                offset = stream.tell()
            pending += data.decode(errors='replace')
            lines = pending.split('\n')
            pending = lines.pop()
            for line in lines:
                if line.startswith('picture capture:'):
                    print(line.rstrip(), flush=True)
                    if line.startswith(f'picture capture: done picture_{args.label},'):
                        return 0
                    if line.startswith('picture capture: rejected'):
                        return 1
            time.sleep(0.25)
        print('No completed capture in 90 seconds; check gameplay and the log.', file=sys.stderr)
        return 1
    finally:
        request.unlink(missing_ok=True)


if __name__ == '__main__':
    raise SystemExit(main())
