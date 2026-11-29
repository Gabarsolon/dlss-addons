"""Compare a quality test's pictures (capture\\) against the native DLAA reference.

The camera sways between shots, so every 256 pixel tile is aligned first.
"""
import glob, os
import numpy as np
from PIL import Image, ImageFilter

folder = os.path.join(os.environ.get('ACS_DIR', '.'), 'capture')  # ACS_DIR: the game folder
NAMES = {0: 'Default', 5: 'E', 10: 'J', 11: 'K', 12: 'L', 13: 'M'}
T = 256


def load(name):
    raw = open(os.path.join(folder, name + '.bin'), 'rb').read()
    w, h, _ = (int(v) for v in np.frombuffer(raw[:12], '<u4'))
    return Image.fromarray(np.frombuffer(raw[12:], np.uint8).reshape(h, w, 4)[..., :3])


def grey(image):
    return np.asarray(image.convert('L'), np.float32)


def blur(a):
    return np.asarray(Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).filter(ImageFilter.BoxBlur(2)), np.float32)


window = np.outer(np.hanning(T), np.hanning(T))
fy, fx = np.fft.fftfreq(T)[:, None], np.fft.rfftfreq(T)[None, :]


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


reference = grey(load('0_2560_model0'))
height, width = reference.shape
images = {'stretch': load('0_1280_input').resize((width, height), Image.BICUBIC)}
for number, name in NAMES.items():
    images[name] = load(f'0_1280_model{number}')
result = {name: ([], [], [], []) for name in images}
for r in range(40, height - T - 40, T):
    for c in range(40, width - T - 40, T):
        a = reference[r:r + T, c:c + T]
        ha = a - blur(a)
        if np.abs(ha).mean() < 3:
            continue
        for name, image in images.items():
            full = grey(image)
            dy, dx = shift_of(a, full[r:r + T, c:c + T])
            if abs(dy) > 30 or abs(dx) > 30:
                continue
            iy, ix = int(round(dy)), int(round(dx))
            pad = full[r + iy - 8:r + iy + T + 8, c + ix - 8:c + ix + T + 8]
            if pad.shape != (T + 16, T + 16):
                continue
            b = moved(pad, dy - iy, dx - ix)[8:-8, 8:-8]
            hb = b - blur(b)
            s = np.s_[16:-16, 16:-16]
            e, match, amount, shift = result[name]
            e.append(np.sqrt(((a[s] - b[s]) ** 2).mean()))
            match.append((ha[s] * hb[s]).sum() / np.sqrt((ha[s] ** 2).sum() * (hb[s] ** 2).sum()))
            amount.append(np.abs(hb[s]).mean() / np.abs(ha[s]).mean())
            shift.append(np.hypot(dy, dx))
print('model    tiles | error vs DLAA | detail match | detail amount | shift px')
for name, (e, match, amount, shift) in result.items():
    print('%-8s %3d | %6.2f | %.3f | %4.0f%% | %.1f' % (name, len(e), np.median(e), np.median(match), 100 * np.median(amount), np.median(shift)))
