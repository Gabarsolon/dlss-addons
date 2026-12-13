"""Compile every HLSL string in the core and its local headers."""
import ctypes, glob, os, re

source = open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'core.cpp'), encoding='utf-8').read()
for header in glob.glob(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', '*.h')):
    source += '\n' + open(header, encoding='utf-8').read()
compiler = ctypes.WinDLL('d3dcompiler_47')


def blob_text(blob):
    table = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    pointer = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(table[3])(blob)
    size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(table[4])(blob)
    return ctypes.string_at(pointer, size).decode(errors='replace')


failed = 0
programs = dict(re.findall(r'(k\w+)\[\] = R"\((.*?)\)";', source, re.S))
# One string can supply several entry points. Check the same combinations as the engine.
entries = re.findall(r'\bcompile\(\s*(k\w+),\s*"(\w+)",\s*"(\w+)"', source)
unchecked = programs.keys() - {name for name, _, _ in entries}
if not entries or unchecked:
    raise SystemExit(f'Missing shader entry points: {sorted(unchecked)}')
for name, entry, profile in entries:
    data = programs[name].encode()
    code, errors = ctypes.c_void_p(), ctypes.c_void_p()
    result = compiler.D3DCompile(data, len(data), None, None, None, entry.encode(), profile.encode(), 0, 0,
                                 ctypes.byref(code), ctypes.byref(errors))
    if result < 0:
        failed += 1
        print(name, profile, entry, 'FAILED', blob_text(errors) if errors else hex(result & 0xffffffff))
    else:
        print(name, entry, profile, 'ok')
print('failed', failed)
raise SystemExit(1 if failed else 0)
