"""Capture pictures to PNG: images.py capture_dir index [x y w h in 0..1 screen units] [scale]"""
import glob, os, struct, sys, zlib
import numpy as np

def load(path):
    raw = open(path, 'rb').read()
    w, h, fmt, pitch = struct.unpack_from('<4I', raw)
    rows = np.frombuffer(raw, np.uint8, offset=16).reshape(h, pitch)
    if fmt == 26:  # R11G11B10_FLOAT
        v = rows[:, :w * 4].copy().view(np.uint32).reshape(h, w)
        def small(bits, mantissa):
            e, m = bits >> mantissa, bits & ((1 << mantissa) - 1)
            return np.where(e == 0, m / (1 << mantissa) * 2.0 ** -14, (1 + m / (1 << mantissa)) * 2.0 ** (e.astype(np.float32) - 15))
        return np.dstack([small(v & 0x7ff, 6), small((v >> 11) & 0x7ff, 6), small(v >> 22, 5)]).astype(np.float32)
    if fmt == 61:  # R8_UNORM, shown as grey; also returns the raw plane for statistics
        plane = rows[:, :w].astype(np.float32) / 255.0
        return np.repeat(plane[..., None], 3, axis=2)
    if fmt == 10:  # R16G16B16A16_FLOAT
        return rows[:, :w * 8].copy().view(np.float16).reshape(h, w, 4)[..., :3].astype(np.float32)
    if fmt == 34:  # R16G16_FLOAT, packed DLSS motion (signed pixel units)
        motion = rows[:, :w * 4].copy().view(np.float16).reshape(h, w, 2).astype(np.float32)
        return np.dstack((motion, np.zeros((h, w), np.float32)))
    if fmt == 41:  # R32_FLOAT, packed reversed depth
        depth = rows[:, :w * 4].copy().view(np.float32).reshape(h, w)
        return np.repeat(depth[..., None], 3, axis=2)
    raise ValueError(f'format {fmt}')

def png(path, rgb):
    h, w, _ = rgb.shape
    data = b''.join(b'\0' + rgb[y].tobytes() for y in range(h))
    def chunk(tag, body):
        return struct.pack('>I', len(body)) + tag + body + struct.pack('>I', zlib.crc32(tag + body))
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>2I5B', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(data, 6)) + chunk(b'IEND', b''))

folder, index, out = sys.argv[1], int(sys.argv[2]), sys.argv[3]
box = [float(a) for a in sys.argv[4:8]] if len(sys.argv) > 7 else [0, 0, 1, 1]
width = int(sys.argv[8]) if len(sys.argv) > 8 else 1280
scales = {}
for path in sorted(glob.glob(os.path.join(folder, f'img_{index:04d}_*.bin'))):
    image = load(path)
    image = np.nan_to_num(image)
    h, w, _ = image.shape
    crop = image[int(box[1] * h):int((box[1] + box[3]) * h), int(box[0] * w):int((box[0] + box[2]) * w)]
    # One scale per kind: the frame before tone mapping is on another range.
    peak = scales.setdefault(path.rsplit('_f', 1)[1].split('_', 1)[1], max(np.percentile(crop, 99.5), 1e-4))
    shown = (np.clip(crop / peak, 0, 1) ** (1 / 2.2) * 255).astype(np.uint8)
    # Nearest-neighbour to a common width, so low resolution pixels stay visible.
    ys = (np.arange(int(shown.shape[0] * width / shown.shape[1])) * shown.shape[1] / width).astype(int)
    xs = (np.arange(width) * shown.shape[1] / width).astype(int)
    name = os.path.splitext(os.path.basename(path))[0] + '.png'
    png(os.path.join(out, name), shown[ys][:, xs])
    print(name, f'{w}x{h}', 'peak', round(float(peak), 3))
