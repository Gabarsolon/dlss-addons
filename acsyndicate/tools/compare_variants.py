"""Variant test results against the native DLAA reference.

For each variant: error and fine detail against the reference (tiles aligned,
because the camera sways), and how much the output changes between consecutive
frames (flicker), next to the same for the reference.
"""
import glob, os
import numpy as np
from PIL import Image, ImageFilter

folder = os.path.join(os.environ.get('ACS_DIR', '.'), 'capture')  # ACS_DIR: the game folder
variants = [line.split() for line in open(os.path.join(os.path.dirname(__file__), 'variants.txt')) if line.strip()]
T = 256
window = np.outer(np.hanning(T), np.hanning(T))
fy, fx = np.fft.fftfreq(T)[:, None], np.fft.rfftfreq(T)[None, :]


def grey(name):
    data = open(os.path.join(folder, name + '.bin'), 'rb').read()
    w, h, _ = (int(v) for v in np.frombuffer(data[:12], '<u4'))
    return np.asarray(Image.fromarray(np.frombuffer(data[12:], np.uint8).reshape(h, w, 4)[..., :3]).convert('L'), np.float32)


def blur(a):
    return np.asarray(Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).filter(ImageFilter.BoxBlur(2)), np.float32)


def shift_of(a, b):
    f = np.fft.rfft2((b - b.mean()) * window) * np.conj(np.fft.rfft2((a - a.mean()) * window))
    f /= np.abs(f) + 1e-6
    c = np.fft.irfft2(f * np.exp(-(fx ** 2 + fy ** 2) * 40), (T, T))
    i, j = np.unravel_index(np.argmax(c), c.shape)

    def sub(v0, v1, v2):
        d = v0 - 2 * v1 + v2
        return 0 if d == 0 else 0.5 * (v0 - v2) / d

    dy = i + sub(c[i - 1, j], c[i, j], c[(i + 1) % T, j])
    dx = j + sub(c[i, j - 1], c[i, j], c[i, (j + 1) % T])
    return (dy + T / 2) % T - T / 2, (dx + T / 2) % T - T / 2


def moved(b, dy, dx):
    gy, gx = np.fft.fftfreq(b.shape[0])[:, None], np.fft.rfftfreq(b.shape[1])[None, :]
    return np.fft.irfft2(np.fft.rfft2(b) * np.exp(2j * np.pi * (gy * dy + gx * dx)), b.shape)


def flicker(frames):
    return float(np.mean([np.percentile(np.abs(frames[k + 1] - frames[k])[:int(os.environ.get("ROWS", 10 ** 6))], 90) for k in range(len(frames) - 1)]))


reference = [grey(f'{k}_ref_output') for k in range(3)]
R = reference[0]
height, width = R.shape
rows = int(os.environ.get("ROWS", height))  # set to leave out the busy bottom of the picture
tiles = [(r, c) for r in range(0, min(rows, height) - T + 1, T // 2) for c in range(340, width - T - 340, T // 2)
         if np.abs(R[r:r + T, c:c + T] - blur(R[r:r + T, c:c + T])).mean() >= 3]
print('reference flicker %.2f, tiles %d' % (flicker(reference), len(tiles)))
print('variant (mip offset, extra jitter) | error vs DLAA | detail match | detail amount | flicker')
for number, (mip, extra) in enumerate(variants):
    frames = [grey(f'{k}_v{number}_output') for k in range(3)]
    errors, matches, amounts = [], [], []
    for r, c in tiles:
        a = R[r:r + T, c:c + T]
        dy, dx = shift_of(a, frames[0][r:r + T, c:c + T])
        if abs(dy) > 30 or abs(dx) > 30:
            continue
        iy, ix = int(round(dy)), int(round(dx))
        pad = frames[0][r + iy - 8:r + iy + T + 8, c + ix - 8:c + ix + T + 8]
        if pad.shape != (T + 16, T + 16):
            continue
        b = moved(pad, dy - iy, dx - ix)[8:-8, 8:-8]
        ha, hb = a - blur(a), b - blur(b)
        s = np.s_[16:-16, 16:-16]
        errors.append(np.sqrt(((a[s] - b[s]) ** 2).mean()))
        matches.append((ha[s] * hb[s]).sum() / np.sqrt((ha[s] ** 2).sum() * (hb[s] ** 2).sum()))
        amounts.append(np.abs(hb[s]).mean() / np.abs(ha[s]).mean())
    print('%d  mip %5s extra %s            | %6.2f | %.3f | %4.0f%% | %.2f' % (
        number, mip, extra, np.median(errors), np.median(matches), 100 * np.median(amounts), flicker(frames)))
