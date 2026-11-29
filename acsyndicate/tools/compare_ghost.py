"""Ghosting test results: how far the output lags behind the current input.

On the pixels the game marks as moving (and just around them), the output's
blurred picture is compared with the blurred current input: a trail or smear from
old frames shows as a difference, fine detail does not.
"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

folder = os.path.join(os.environ.get('ACS_DIR', '.'), 'capture')  # ACS_DIR: the game folder
out = sys.argv[1]
COMBOS = ['bias 0', 'bias 0.5', 'bias 1']


def raw(name):
    data = open(os.path.join(folder, name + '.bin'), 'rb').read()
    w, h, _ = (int(v) for v in np.frombuffer(data[:12], '<u4'))
    return data[12:], w, h


def rgb(name):
    data, w, h = raw(name)
    return Image.fromarray(np.frombuffer(data, np.uint8).reshape(h, w, 4)[..., :3])


def marks(name):
    data, w, h = raw(name)
    return (np.frombuffer(data, '<u4').reshape(h, w) >> 30) > 0


def soft(image):
    return np.asarray(image.filter(ImageFilter.GaussianBlur(2.5)), np.float32)


print('combination | lag on moving objects | lag on still things | moving area')
worst = {}
for g, label in enumerate(COMBOS):
    moving_lag, still_lag, area = [], [], []
    for k in range(6):
        output = rgb(f'{k}_g{g}_output')
        current = rgb(f'{k}_g{g}_color').resize(output.size, Image.BICUBIC)
        mask = marks(f'{k}_g{g}_marks')
        grown = np.asarray(Image.fromarray(mask.astype(np.uint8) * 255).filter(ImageFilter.MaxFilter(9))
                           .resize(output.size, Image.NEAREST)) > 0
        difference = np.abs(soft(output) - soft(current)).mean(2)
        moving_lag.append(np.percentile(difference[grown], 98))
        still_lag.append(np.percentile(difference[~grown], 98))
        area.append(grown.mean())
        if k == 3:
            worst[g] = (difference, grown, output, current)
    print('%-11s | %20.2f | %19.2f | %.0f%%' % (label, np.mean(moving_lag), np.mean(still_lag), 100 * np.mean(area)))

# where it lags most on a moving object, for looking at
difference, grown, output, current = worst[0]
d = np.where(grown, difference, 0)
h, w = d.shape
blocks = d[:h // 80 * 80, :w // 80 * 80].reshape(h // 80, 80, w // 80, 80).mean((1, 3))
r, c = np.unravel_index(np.argmax(blocks), blocks.shape)
x, y = max(0, min(w - 360, c * 80 - 140)), max(0, min(h - 300, r * 80 - 110))
box = (x, y, x + 360, y + 300)
sheet = Image.new('RGB', (4 * 546, 2 * 456), (0, 255, 0))
tiles = [('input', current)] + [(COMBOS[g], worst[g][2]) for g in range(len(COMBOS))]
for i, (label, image) in enumerate(tiles):
    tile = image.crop(box).resize((540, 450), Image.NEAREST)
    tile = Image.fromarray((255 * (np.asarray(tile, np.float32) / 255) ** 0.7).astype(np.uint8))
    ImageDraw.Draw(tile).rectangle([0, 0, 80, 16], fill=(0, 0, 0))
    ImageDraw.Draw(tile).text((4, 2), label, fill=(255, 255, 0))
    sheet.paste(tile, ((i % 4) * 546, (i // 4) * 456))
sheet.save(os.path.join(out, 'ghost.png'))
view = np.asarray(output, np.float32) * 0.5
view[..., 0] = np.clip(view[..., 0] + np.where(grown, difference * 8, 0), 0, 255)
Image.fromarray(view.astype(np.uint8)).resize((1280, 720)).save(os.path.join(out, 'lag.png'))
