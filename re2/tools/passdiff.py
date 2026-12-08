"""Compare the pass images of two F12 captures (two render scales, camera still).

passdiff.py capture_dir low_index high_index out_dir [top]
Passes are matched by (kind, shader hash, output slot, occurrence). Each is shrunk to a common size;
the ones that differ most are ranked and saved as low|high side-by-side PNGs."""
import collections
import glob
import os
import re
import sys

import cv2
import numpy as np


def load(folder, index):
    items = collections.OrderedDict()
    seen = collections.Counter()
    for path in sorted(glob.glob(os.path.join(folder, f'pass_{index:04d}_e*.p?m'))):
        m = re.search(r'_e(\d+)_(\w)_(\w{8})_s(\d+)_w(\d+)\.p[gp]m$', os.path.basename(path))
        event, kind, shash, slot, width = int(m[1]), m[2], m[3], int(m[4]), int(m[5])
        key = (kind, shash, slot)
        seen[key] += 1
        items[key + (seen[key],)] = (event, path, width)
    return items


def read(path):
    data = open(path, 'rb').read()
    kind, size, _, body = data.split(b'\n', 3)
    w, h = map(int, size.split())
    channels = 1 if kind == b'P5' else 3
    return np.frombuffer(body, np.uint8)[:w * h * channels].reshape(h, w, channels)


folder, low_index, high_index, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
top = int(sys.argv[5]) if len(sys.argv) > 5 else 12
os.makedirs(out, exist_ok=True)
low, high = load(folder, low_index), load(folder, high_index)
rows = []
for key, (event, path, width) in low.items():
    if key not in high:
        continue
    a = read(path).astype(np.float32)
    b = read(high[key][1]).astype(np.float32)
    small = (320, 180)
    a = cv2.resize(a.mean(axis=2) if a.ndim == 3 else a, small, interpolation=cv2.INTER_AREA)
    b = cv2.resize(b.mean(axis=2) if b.ndim == 3 else b, small, interpolation=cv2.INTER_AREA)
    rows.append((float(np.abs(a - b).mean()), key, event, high[key][0], path, high[key][1]))
rows.sort(reverse=True, key=lambda r: r[0])
print(f'{len(low)} low passes, {len(high)} high passes, {len(rows)} matched')
print('rank diff kind hash slot occ | low event, high event | sizes')
for rank, (diff, key, ev_low, ev_high, low_path, high_path) in enumerate(rows[:top], 1):
    a, b = read(low_path), read(high_path)
    print(f'{rank:2d} {diff:6.2f} {key[0]} {key[1]} s{key[2]} #{key[3]} | {ev_low} {ev_high} | {a.shape[1]}x{a.shape[0]} {b.shape[1]}x{b.shape[0]}')
    tiles = []
    for image in (a, b):
        image = cv2.resize(image if image.ndim == 3 else image[..., None], (640, 360), interpolation=cv2.INTER_AREA)
        if image.ndim == 2:
            image = image[..., None]
        image = np.repeat(image, 3, axis=2) if image.shape[2] == 1 else image[..., ::-1]
        tiles.append(np.ascontiguousarray(image))
    cv2.putText(tiles[0], f'low e{ev_low}', (8, 24), cv2.FONT_HERSHEY_SIMPLEX, 0.7, (0, 255, 255), 2)
    cv2.putText(tiles[1], f'high e{ev_high} {key[0]} {key[1]}', (8, 24), cv2.FONT_HERSHEY_SIMPLEX, 0.7, (0, 255, 255), 2)
    cv2.imwrite(os.path.join(out, f'{rank:02d}_{key[0]}_{key[1]}_s{key[2]}.png'), np.hstack(tiles))
