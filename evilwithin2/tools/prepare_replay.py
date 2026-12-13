"""Prepare private, shader-free inputs for the development DLAA replay helper.

Usage: prepare_replay.py <capture folder> <output folder>. Requires NumPy.
Rendered pixels and local replay artifacts should remain outside git.
"""
import json
import pathlib
import re
import struct
import sys

import numpy as np
from analyze_hdr import read


def main(source, destination):
    colors = sorted(source.glob('*_opaque_*.raw'))
    motions = sorted(source.glob('*_motion_*.raw'))
    corrected = sorted(source.glob('*_flow_vectors_*.raw'))
    if corrected and len(corrected) != 3:
        raise ValueError('Incomplete corrected motion capture')
    if len(colors) != 3 or len(motions) != 3:
        raise ValueError('Replay needs three matching opaque/motion crops')
    text = (source / 'events.txt').read_text()
    full_width, full_height = map(int, re.search(r'SCREEN (\d+)x(\d+)', text).groups())
    extents = re.findall(r'DLSS_EXTENTS frame=\d+ input_width=(\d+) input_height=(\d+)',text)
    if extents:
        sizes = {tuple(map(int,value)) for value in extents}
        if len(sizes) != 1: raise ValueError('Render extent changed within the capture')
        full_width,full_height = next(iter(sizes))
    offsets = [(float(x), float(y)) for x, y in re.findall(
        r'RENDERED_JITTER frame=\d+ x=([\d.eE+-]+) y=([\d.eE+-]+)', text)]
    times = [float(value) for value in re.findall(r'REPLAY_INPUTS frame=\d+ frame_ms=([\d.eE+-]+)', text)]
    composition = re.findall(r'TEMPORAL_COLOR includes_transparency=(\d+)(?: own_effect_resolve=(\d+))?', text)
    color_includes_transparency = None
    separate_effect_resolve = False
    if composition:
        if len(set(composition)) != 1:
            raise ValueError('Colour composition changed within the capture')
        color_includes_transparency = bool(int(composition[0][0]))
        separate_effect_resolve = bool(int(composition[0][1] or 0))
    if len(offsets) != 3 or len(times) != 3:
        raise ValueError('Missing replay metadata')
    destination.mkdir(parents=True, exist_ok=True)
    width = height = 0
    frames = []
    for i, (color_path, motion_path) in enumerate(zip(colors, motions)):
        color, motion = read(color_path), read(motion_path)
        if color.shape != motion.shape or color.shape[-1] != 4:
            raise ValueError('Mismatched colour/motion extents')
        height, width = color.shape[:2]
        if not np.isfinite(color[..., :3]).all():
            raise ValueError('Non-finite colour input')
        color[..., 3] = 1  # matches the actual DLAA preparation shader
        color.astype('<f2').tofile(destination / f'color{i}.bin')
        if corrected:
            vectors = read(corrected[i])
            if vectors.shape[:2] != motion.shape[:2] or vectors.shape[-1] != 2:
                raise ValueError('Mismatched corrected motion extents')
            # Captured NGX vectors are previous-minus-current input pixels.
            motion[..., :2] = -vectors / [full_width, full_height]
        # Cropping does not change velocities in pixels. The helper's prepare
        # shader multiplies by its cropped extents, so adjust native UV units.
        motion[..., 0] *= full_width / width
        motion[..., 1] *= full_height / height
        finite_xy = np.isfinite(motion[..., :2]).all(axis=-1)
        motion[..., :2] = np.where(finite_xy[..., None], motion[..., :2], 0)
        motion.astype('<f2').tofile(destination / f'motion{i}.bin')
        # Native MRT2.w is linear view depth: z=4/(1-device_depth).
        linear = motion[..., 3]
        depth = np.ones_like(linear)
        valid = np.isfinite(linear) & (linear > 0)
        depth[valid] = np.clip(1-4/linear[valid], 0, 1)
        packed = np.zeros((height, width, 2), dtype='<u4')
        packed[..., 0] = depth.astype('<f4').view('<u4')
        packed.tofile(destination / f'depth{i}.bin')
        pixels = motion[..., :2] * [width, height]
        print(i, 'motion pixels median/max magnitude', np.percentile(np.linalg.norm(pixels, axis=-1), [50, 100]),
              'device depth min/max', [float(depth.min()), float(depth.max())], 'frame_ms', times[i])
        frames.append({'jitter': offsets[i], 'frame_ms': times[i]})
    manifest = {'width': width, 'height': height, 'frames': frames,
                'full_width': full_width, 'full_height': full_height,
                'color_includes_transparency': color_includes_transparency,
                'separate_effect_resolve': separate_effect_resolve,
                'note': 'Depth reconstructed from captured half-float linear depth; repeat-three-frame replay is diagnostic, not exact game history.'}
    if separate_effect_resolve:
        manifest['note'] += ' This replays opaque NGX input only; the game resolves transparency separately.'
        print('Opaque NGX replay only: separate transparent effects are not reproduced.')
    (destination / 'manifest.json').write_text(json.dumps(manifest, indent=2))
    with (destination / 'manifest.bin').open('wb') as stream:
        stream.write(struct.pack('<4I', 0x32574554, width, height, 3))
        for frame in frames:
            stream.write(struct.pack('<3f', *frame['jitter'], frame['frame_ms']))
    print('Prepared replay', width, height, 'in', destination)


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]))
