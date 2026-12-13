"""Compare a focused manual capture's native/DLAA HDR and bloom (requires NumPy).

Usage: python tools/analyze_hdr.py <capture folder>
Reads pitched RGBA16F and R11G11B10_FLOAT raw exports; writes no game images.
"""
import pathlib
import re
import sys

import numpy as np


def read(path):
    match = re.search(r'_(\d+)x(\d+)_f(\d+)_p(\d+)\.raw$', path.name)
    width, height, fmt, pitch = map(int, match.groups())
    rows = np.fromfile(path, dtype=np.uint8).reshape(height, pitch)
    if fmt == 61:
        return rows[:, :width].astype(np.float32).reshape(height, width, 1) / 255
    if fmt == 10:
        return rows[:, :width * 8].copy().view('<f2').reshape(height, width, 4).astype(np.float32)
    if fmt == 41:
        return rows[:, :width * 4].copy().view('<f4').reshape(height, width, 1)
    if fmt == 34:
        return rows[:, :width * 4].copy().view('<f2').reshape(height, width, 2).astype(np.float32)
    if fmt != 26:
        raise ValueError(f'Unsupported format {fmt}')
    packed = rows[:, :width * 4].copy().view('<u4').reshape(height, width)
    channels = []
    for shift, mantissa_bits in ((0, 6), (11, 6), (22, 5)):
        value = (packed >> shift) & ((1 << (mantissa_bits + 5)) - 1)
        exponent = (value >> mantissa_bits).astype(np.int32)
        mantissa = (value & ((1 << mantissa_bits) - 1)).astype(np.float32)
        channel = np.ldexp(1 + mantissa / (1 << mantissa_bits), exponent - 15)
        channel = np.where(exponent == 0, np.ldexp(mantissa, 1 - 15 - mantissa_bits), channel)
        channel = np.where(exponent == 31, np.where(mantissa == 0, np.inf, np.nan), channel)
        channels.append(channel)
    return np.stack(channels, axis=-1)


def luma(image):
    return image[..., :3] @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)


def analyze_temporal(folder):
    series = {}
    for label in ('opaque', 'resolve'):
        frames = sorted(folder.glob(f'*_{label}_*.raw'))
        if len(frames) != 3:
            raise ValueError(f'Expected three {label} frames; got {len(frames)}')
        values = []
        for path in frames:
            image = read(path)
            y = luma(image)
            print(label, path.name, 'finite RGB', float(np.isfinite(image[..., :3]).mean()),
                  'mean luminance', float(y.mean()), 'p99/max', np.percentile(y, [99, 100]))
            values.append(y)
        series[label] = np.stack(values)
    text = (folder / 'events.txt').read_text()
    offsets = [(float(x), float(y)) for x, y in re.findall(
        r'RENDERED_JITTER frame=\d+ x=([\d.eE+-]+) y=([\d.eE+-]+)', text)]
    print('Rendered offsets:', offsets)
    # Align raw samples into resolved screen coordinates for a stationary camera.
    # Keep two pixels away from the crop boundary; no extrapolated border values.
    aligned = []
    for image, (x, y) in zip(series['opaque'], offsets):
        dx, dy = int(np.floor(x)), int(np.floor(y))
        fx, fy = x-dx, y-dy
        height, width = image.shape
        def part(ox, oy):
            return image[2+dy+oy:height-2+dy+oy, 2+dx+ox:width-2+dx+ox]
        aligned.append((1-fy)*((1-fx)*part(0, 0)+fx*part(1, 0)) +
                       fy*((1-fx)*part(0, 1)+fx*part(1, 1)))
    if len(aligned) == 3:
        series['opaque_aligned'] = np.stack(aligned)
    for label, values in series.items():
        delta = np.diff(values, axis=0)
        print(label, 'adjacent mean abs', np.mean(np.abs(delta), axis=(1, 2)),
              'adjacent RMS', np.sqrt(np.mean(delta**2, axis=(1, 2))),
              'temporal RMS', float(np.sqrt(np.mean(np.var(values, axis=0)))))
        # Smooth lit regions help separate illumination changes from fine edges.
        reference = values.mean(axis=0)
        gx = np.abs(np.diff(reference, axis=1, prepend=reference[:, :1]))
        gy = np.abs(np.diff(reference, axis=0, prepend=reference[:1]))
        mask = (gx+gy < .002) & (reference > .005)
        print('  smooth lit region pixels', int(mask.sum()), 'temporal RMS',
              float(np.sqrt(np.mean(np.var(values[:, mask], axis=0)))) if mask.any() else 'none')


def main(folder):
    if list(folder.glob('*_resolve_*.raw')):
        analyze_temporal(folder)
        return
    images = {}
    for label in ('opaque', 'layer', 'native', 'resolved_hdr', 'dlaa', 'highlight_input', 'tonemap_input', 'bloom', 'game_exposure', 'dlss_exposure'):
        matches = sorted(folder.glob(f'*_{label}_*.raw'))
        if not matches:
            print(label, 'MISSING (check capture mode, dimensions and staging budget)')
            continue
        if len(matches) != 1:
            raise ValueError(f'Ambiguous {label}: {len(matches)} files')
        image = images[label] = read(matches[0])
        if label == 'dlss_exposure':
            print(label, 'linear exposure supplied to DLAA', image.ravel().tolist())
            continue
        if label == 'game_exposure':
            print(label, 'log luminance / linear exposure', image.reshape(-1,2).tolist())
            continue
        y = luma(image)
        print(label, image.shape, 'finite RGB', float(np.isfinite(image[..., :3]).mean()),
              'luma mean', float(np.mean(y)), 'percentiles', np.percentile(y, [0, 50, 90, 99, 99.9, 100]),
              'fraction >1/>10/>100', [float(np.mean(y > value)) for value in (1, 10, 100)])
        if label == 'layer':
            print('  alpha percentiles', np.percentile(image[..., 3], [0, 50, 90, 100]))
    if {'opaque', 'layer', 'native'} <= images.keys():
        opaque, layer, native = (images[key] for key in ('opaque', 'layer', 'native'))
        expected = np.clip(opaque[..., :3] * layer[..., 3:4] + layer[..., :3], 0, 1024)
        print('Native minus unfiltered composition: mean absolute RGB',
              np.mean(np.abs(native[..., :3] - expected), axis=(0, 1)))
    if {'native', 'dlaa'} <= images.keys() and images['native'].shape[:2] != images['dlaa'].shape[:2]:
        print('Native/DLSS images have different SR extents; direct pixel comparison skipped.')
    elif {'native', 'dlaa'} <= images.keys():
        native, dlaa = (images[key][..., :3] for key in ('native', 'dlaa'))
        print('DLAA/native RGB mean ratio', np.mean(dlaa, axis=(0, 1)) / np.maximum(np.mean(native, axis=(0, 1)), 1e-8))
        print('DLAA minus native: mean absolute RGB', np.mean(np.abs(dlaa - native), axis=(0, 1)))
        bright = luma(native) > np.percentile(luma(native), 99)
        print('Native brightest 1%: mean luma native/DLAA', float(luma(native)[bright].mean()), float(luma(dlaa)[bright].mean()))


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]))
