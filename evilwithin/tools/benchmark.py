"""Record bounded frame timing without focusing the game or changing renderer settings.

Requires the development core. Results go in tewbenchmark next to the executable.
No frame captures, debugger attachment, saved-setting writes, or window changes.
"""
import argparse
import csv
import ctypes
import json
import os
from pathlib import Path
import secrets
import subprocess
import time


def tick_ms():
    return ctypes.windll.kernel32.GetTickCount64()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--game', type=Path, required=True)
    parser.add_argument('--cases', nargs='+', choices=['baseline'], default=['baseline'])
    parser.add_argument('--seconds', type=int, default=12, choices=range(3, 31))
    parser.add_argument('--warmup', type=int, default=4, choices=range(2, 16))
    args = parser.parse_args()
    ctypes.windll.kernel32.GetTickCount64.restype = ctypes.c_ulonglong
    root = args.game / 'tewbenchmark'
    root.mkdir(exist_ok=True)
    ready_deadline = time.monotonic() + 30
    while True:
        try:
            ready = root / 'ready.txt'
            state = ready.read_text().split()
            binary = 'tewdlss.addon64' if state[-1:] == ['standalone'] else 'tewdlss_core.dll'
            if ready.stat().st_mtime_ns >= (args.game / binary).stat().st_mtime_ns and state[:1] == ['3']:
                break
        except (FileNotFoundError, PermissionError):
            pass
        if time.monotonic() >= ready_deadline:
            raise SystemExit('The installed benchmark core has not presented yet. No request was submitted.')
        time.sleep(0.25)
    monitor_path = root / ('gpu-' + time.strftime('%Y%m%d-%H%M%S') + '.csv')
    results = []
    with monitor_path.open('w', newline='') as monitor:
        gpu_csv = csv.writer(monitor)
        gpu_csv.writerow(['tick', 'gpu_percent', 'graphics_mhz', 'power_w', 'temperature_c'])
        for case in args.cases:
            request = secrets.randbelow(2**30) + 1
            pending = root / 'request.tmp'
            pending.write_text(f'[benchmark]\nRequest={request}\nCase={case}\nSeconds={args.seconds}\nWarmup={args.warmup}\nExpiresTick={tick_ms() + 10000}\n', encoding='ascii')
            os.replace(pending, root / 'request.ini')
            expiry = time.monotonic() + args.warmup + args.seconds + 25
            found = None
            while time.monotonic() < expiry:
                try:
                    with (root / 'results-v3.csv').open(newline='') as f:
                        found = next((r for r in csv.DictReader(f) if r['request'] == str(request)), None)
                except (FileNotFoundError, PermissionError):
                    pass
                if found:
                    break
                sample_tick = tick_ms()
                query = subprocess.run(
                    ['nvidia-smi', '--query-gpu=utilization.gpu,clocks.current.graphics,power.draw,temperature.gpu', '--format=csv,noheader,nounits'],
                    capture_output=True, text=True, timeout=5, creationflags=subprocess.CREATE_NO_WINDOW,
                )
                if query.returncode == 0:
                    for row in csv.reader(query.stdout.splitlines(), skipinitialspace=True):
                        if len(row) == 4:
                            gpu_csv.writerow([sample_tick, *row])
                    monitor.flush()
                time.sleep(0.8)
            if found is None:
                (root / 'request.ini').unlink(missing_ok=True)
                raise SystemExit('No benchmark result: the game may be paused, stopped, or using an older core. No focus change was attempted; an accepted case restores on its next present after its deadline.')
            results.append(found)
            print(json.dumps(found), flush=True)
            if found['status'] != 'complete':
                raise SystemExit('Memory safeguard stopped measurements. Close the game if its memory continues growing; the benchmark does not terminate it.')
    print('GPU samples:', monitor_path, flush=True)


if __name__ == '__main__':
    main()
