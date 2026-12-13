"""Compare the passes of an F10 flicker test.

flicker.py <game>\\flicker [x y w h]   region as 0..1 of the screen, default the right third
Prints how much each pixel's brightness changes over the saved frames (0..255)
and writes <pass>_std.png (brighter = less stable) and <pass>_crop.png there.
A still camera is assumed; wind and fire move in every pass, so compare passes.
"""
import os
import struct
import sys

import numpy as np
from PIL import Image

PASSES = ['base', 'clamp_edge', 'no_ao_patch', 'jitter_off']


def load(path):
    with open(path, 'rb') as file:
        width, height = struct.unpack('<2I', file.read(8))
        return np.frombuffer(file.read(), np.uint8).reshape(height, width)


folder = sys.argv[1]
x, y, w, h = map(float, sys.argv[2:6]) if len(sys.argv) > 2 else (0.66, 0.25, 0.34, 0.65)
print(f'{"pass":14} {"frames":>6} {"region std":>10} {"region >4":>9} {"screen std":>10}')
for name in PASSES:
    paths = [os.path.join(folder, f'{name}_{n:02}.luma') for n in range(16)]
    frames = [load(path) for path in paths if os.path.exists(path)]
    if len(frames) < 2:
        print(f'{name:14} {len(frames):6} missing')
        continue
    deviation = np.stack(frames).astype(np.float32).std(axis=0)
    height, width = deviation.shape
    box = (slice(int(y * height), int((y + h) * height)), slice(int(x * width), int((x + w) * width)))
    region = deviation[box]
    print(f'{name:14} {len(frames):6} {region.mean():10.3f} {100 * (region > 4).mean():8.2f}% {deviation.mean():10.3f}')
    Image.fromarray(np.uint8(np.clip(deviation * 16, 0, 255))).save(os.path.join(folder, f'{name}_std.png'))
    Image.fromarray(frames[0][box]).save(os.path.join(folder, f'{name}_crop.png'))
