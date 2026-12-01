"""Profile the current render mode; keep the game focused and the camera still."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game-dir', type=Path, default=Path(os.environ.get('ACS_DIR', '.')))
    parser.add_argument('--compare-shadows', '--compare-shadow-slots', dest='compare_shadow_slots', action='store_true',
                        help='Compare original/optimized/original shadow correction.')
    args = parser.parse_args()
    folder = args.game_dir.resolve()
    log = folder / 'acsdlss.log'
    if not log.is_file():
        parser.error('No acsdlss.log found; start the game with the development build first.')
    offset = log.stat().st_size
    env = dict(os.environ, ACS_DIR=str(folder))
    print('Focus the game, keep the camera still, and leave settings unchanged for about 30 seconds.', flush=True)
    trigger = 'run_shadow_compare' if args.compare_shadow_slots else 'run_profile'
    print('Comparing original and optimized shadows with correction enabled.' if args.compare_shadow_slots else
          'The middle interval temporarily disables shadow correction and may flicker.', flush=True)
    subprocess.run([sys.executable, '-u', str(Path(__file__).with_name('arm.py')), trigger],
                   env=env, check=True)
    pending = ''
    cancelled = False
    try:
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            with log.open('rb') as stream:
                stream.seek(offset)
                data = stream.read()
                offset = stream.tell()
            pending += data.decode(errors='replace')
            lines = pending.split('\n')
            pending = lines.pop()
            for line in lines:
                if line.startswith('profile:'):
                    print(line.rstrip(), flush=True)
                    if line.startswith('profile: cancelled'):
                        cancelled = True
                    if line.startswith('profile: done'):
                        return 2 if cancelled else 0
            time.sleep(0.5)
        print('No completed profile within 180 seconds. Check the development build and game log.', file=sys.stderr)
        return 1
    finally:
        (folder / trigger).unlink(missing_ok=True)


if __name__ == '__main__':
    raise SystemExit(main())
