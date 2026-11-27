"""List the passes after the TAA resolve in a probe capture and how their pixel shaders address textures.

usage: python after_taa.py <nfs16probe folder> [capture file]
"""
import ctypes
import os
import re
import sys
from ctypes import byref, c_size_t, c_void_p

TAA = 'cs=71d3ee44'


def disassemble(path):
    data = open(path, 'rb').read()
    blob = c_void_p()
    ctypes.windll.LoadLibrary('d3dcompiler_47.dll').D3DDisassemble(data, c_size_t(len(data)), 0, None, byref(blob))
    table = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(c_void_p))[0], ctypes.POINTER(c_void_p))
    get_pointer = ctypes.WINFUNCTYPE(c_void_p, c_void_p)(table[3])
    return ctypes.string_at(get_pointer(blob)).decode('latin1')


def events(path):
    frame, current = 0, None
    for line in open(path):
        if line.startswith('CB '):
            break
        if line.startswith('=== PRESENT'):
            if current:
                yield current
            frame, current = frame + 1, None
        elif line.startswith('['):
            if current:
                yield current
            current = {'frame': frame, 'head': line.strip(), 'views': []}
        elif current:
            m = re.match(r'\s+(rt|depth|t|u)(\d+) res=0*(\w+) (\d+x\d+) fmt=(\d+)', line)
            if m:
                current['views'].append((m[1], int(m[2]), m[3][-6:], m[4]))


folder = sys.argv[1]
capture = os.path.join(folder, sys.argv[2] if len(sys.argv) > 2 else 'capture_00.txt')
after = False
for e in events(capture):
    if e['frame'] != 1:
        continue
    if TAA in e['head']:
        after = True
    if not after:
        continue
    size = re.search(r'(?:viewport|groups)=([\dx]+)', e['head'])[1]
    shader = re.search(r'\b(ps|cs)=(\w+)', e['head'])
    outputs = [f'{v[2]}:{v[3]}' for v in e['views'] if v[0] in ('rt', 'u')]
    inputs = [f't{v[1]}={v[2]}:{v[3]}' for v in e['views'] if v[0] == 't' and v[1] < 4]
    notes = []
    path = os.path.join(folder, 'shaders', f'{shader[1]}_{shader[2]}.cso')
    if os.path.exists(path):
        asm = disassemble(path)
        if re.search(r'dcl_input_ps_siv.*position', asm):
            notes.append('SV_Position')
        if re.search(r'^\s*ld(_indexable|_aoffimmi|ms)?[ (_]', asm, re.M):
            notes.append('Load')
        names = re.findall(r'//\s+float\d?\s+(\w*(?:[Ss]ize|[Rr]es|[Tt]exel|[Ii]nv|[Ss]cale)\w*);.*?(?<!\[unused\])$', asm, re.M)
        notes += names[:5]
    print(e['head'].split()[1], shader[0], size, 'out', outputs, 'in', inputs, notes)
