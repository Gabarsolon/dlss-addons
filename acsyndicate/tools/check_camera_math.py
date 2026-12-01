"""Check the compiled camera transforms against independent matrix identities.

Requires NumPy and the Visual Studio x64 build tools used by build.bat. All
fixtures are synthetic; no game captures or shader data are required.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

import numpy as np


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--vcvars', type=Path, default=Path(os.environ.get(
        'ProgramFiles(x86)', r'C:\Program Files (x86)')) /
        'Microsoft Visual Studio/2022/BuildTools/VC/Auxiliary/Build/vcvars64.bat')
    args = parser.parse_args()
    header = Path(__file__).resolve().parents[1] / 'src/camera_math.h'
    rng = np.random.default_rng(20261130)
    rows = []
    expected_projection, expected_inverse, expected_temporal = [], [], []
    expected_ao = []
    sizes = [(1280, 720), (1707, 960), (1485, 835), (853, 480), (2560, 1440)]
    for i in range(160):
        width, height = sizes[i % len(sizes)]
        v = rng.normal(size=166).astype('<f4')
        projection = np.array([[1.1, 0, .001, 0], [0, 1.8, -.001, 0],
                               [0, 0, .01, .1], [0, 0, -1, 0]], dtype=float)
        rotation, _ = np.linalg.qr(rng.normal(size=(3, 3)))
        view = np.eye(4)
        view[:3, :3] = rotation
        view[:3, 3] = rng.uniform(-20, 20, 3)
        untranslated = view.copy()
        untranslated[:3, 3] = 0
        for start, matrix in [(10, projection), (14, projection @ view),
                              (18, projection @ untranslated),
                              (23, np.linalg.inv(projection)),
                              (27, np.linalg.inv(projection @ view))]:
            v[start * 4:(start + 4) * 4] = matrix.ravel()
        v[128:130] = [1 / width, 1 / height]
        v[6:8] = [1 / width, 1 / height]
        v[164:166] = rng.uniform(-.75, .75, 2)
        x, y = v[164:166].astype(float)
        transform = np.eye(4)
        transform[0, 3] = 2 * x * float(v[128])
        transform[1, 3] = -2 * y * float(v[129])
        p, inv = v[:164].copy(), v[:164].copy()
        for start in [10, 14, 18]:
            p[start * 4:(start + 4) * 4] = (transform @
                v[start * 4:(start + 4) * 4].reshape(4, 4)).ravel()
        for start in [23, 27]:
            result = (v[start * 4:(start + 4) * 4].reshape(4, 4) @
                      np.linalg.inv(transform)).ravel()
            p[start * 4:(start + 4) * 4] = result
            inv[start * 4:(start + 4) * 4] = result
        temporal = v[:164].copy()
        transform[0, 3] = 2 * x / width
        transform[1, 3] = -2 * y / height
        temporal[32:48] = (transform @ v[32:48].reshape(4, 4)).ravel()
        rows.append(v)
        expected_projection.append(p)
        expected_inverse.append(inv)
        expected_temporal.append(temporal)
        ray = np.array([[float(v[8]), 0, float(v[10])],
                        [0, float(v[9]), float(v[11])], [0, 0, 1]])
        translate_uv = np.eye(3)
        translate_uv[0, 2] = -x * float(v[6])
        translate_uv[1, 2] = -y * float(v[7])
        corrected_ray = ray @ translate_uv
        ao = v[:164].copy()
        ao[10], ao[11] = corrected_ray[0, 2], corrected_ray[1, 2]
        expected_ao.append(ao)

    with tempfile.TemporaryDirectory(prefix='acs-camera-math-') as name:
        folder = Path(name)
        np.asarray(rows, dtype='<f4').tofile(folder / 'input.bin')
        (folder / 'check.cpp').write_text('''
#include <fstream>
#include <cstring>
#include <cmath>
#include <initializer_list>
#include "''' + header.as_posix() + '''"
int main() {
    std::ifstream input("input.bin", std::ios::binary);
    std::ofstream output("output.bin", std::ios::binary);
    float v[166], copy[164];
    while (input.read(reinterpret_cast<char *>(v), sizeof(v))) {
        for (int mode = 0; mode < 4; ++mode) {
            std::memcpy(copy, v, sizeof(copy));
            if (mode == 0) shift_camera_projection(copy, v[164], v[165]);
            if (mode == 1) shift_camera_inverse(copy, v[164], v[165]);
            if (mode == 2) shift_temporal_motion(copy, v[164], v[165],
                unsigned(std::round(1 / v[128])), unsigned(std::round(1 / v[129])));
            if (mode == 3) shift_ao_camera(copy, v[164], v[165]);
            output.write(reinterpret_cast<char *>(copy), sizeof(copy));
        }
    }
    return input.eof() && output.good() ? 0 : 1;
}
''', encoding='utf-8')
        setup = '' if shutil.which('cl') else f'call "{args.vcvars}" >nul || exit /b 1\n'
        (folder / 'check.bat').write_text('@echo off\n' + setup +
            'cl /nologo /EHsc /O2 /std:c++20 check.cpp /Fe:check.exe >nul || exit /b 1\n'
            'check.exe\n', encoding='utf-8')
        subprocess.run(['cmd', '/d', '/c', str(folder / 'check.bat')], cwd=folder, check=True)
        actual = np.fromfile(folder / 'output.bin', '<f4').reshape(-1, 4, 164)

    original = np.asarray(rows, dtype='<f4')[:, :164]
    for mode, expected, changed in [
        (0, expected_projection, list(range(40, 88)) + list(range(92, 124))),
        (1, expected_inverse, list(range(92, 124))),
        (2, expected_temporal, list(range(32, 40))),
        (3, expected_ao, [10, 11]),
    ]:
        np.testing.assert_allclose(actual[:, mode], expected, rtol=2e-6, atol=2e-5)
        untouched = np.ones(164, dtype=bool)
        untouched[changed] = False
        np.testing.assert_array_equal(actual[:, mode, untouched].view('u4'),
                                      original[:, untouched].view('u4'))
    print('Projection, inverse, temporal motion and AO rays: 160 cases passed; unrelated data unchanged.')


if __name__ == '__main__':
    main()
