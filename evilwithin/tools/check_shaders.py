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
for name, text in re.findall(r'(k\w+)\[\] = R"\((.*?)\)";', source, re.S):
    entry = re.search(r'\b(\w*main\w*|vs|ps)\s*\(', text)
    entry = entry[1] if entry else 'main'
    profile = 'gs_5_0' if 'maxvertexcount' in text else 'cs_5_0' if 'numthreads' in text else 'vs_5_0' if entry == 'vs' or ('SV_VertexID' in text and 'SV_Target' not in text) else 'ps_5_0'
    data = text.encode()
    code, errors = ctypes.c_void_p(), ctypes.c_void_p()
    result = compiler.D3DCompile(data, len(data), None, None, None, entry.encode(), profile.encode(), 0, 0,
                                 ctypes.byref(code), ctypes.byref(errors))
    if result < 0:
        failed += 1
        print(name, profile, entry, 'FAILED', blob_text(errors) if errors else hex(result & 0xffffffff))
    else:
        print(name, profile, 'ok')
print('failed', failed)
raise SystemExit(1 if failed else 0)
