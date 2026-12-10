"""disasm.py <shader.cso> [...]: print D3DDisassemble output (stdout only, never commit it)."""
import ctypes
import sys

d3d = ctypes.WinDLL('d3dcompiler_47')


def disassemble(data):
    blob = ctypes.c_void_p()
    hr = d3d.D3DDisassemble(data, ctypes.c_size_t(len(data)), 0, None, ctypes.byref(blob))
    if hr:
        raise OSError(f'D3DDisassemble 0x{hr & 0xffffffff:08x}')
    vtable = ctypes.cast(ctypes.cast(blob, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    pointer = ctypes.WINFUNCTYPE(ctypes.c_void_p, ctypes.c_void_p)(vtable[3])(blob)
    size = ctypes.WINFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p)(vtable[4])(blob)
    text = ctypes.string_at(pointer, size).rstrip(b'\0').decode('ascii', 'replace')
    ctypes.WINFUNCTYPE(ctypes.c_ulong, ctypes.c_void_p)(vtable[2])(blob)
    return text


if __name__ == '__main__':
    for path in sys.argv[1:]:
        with open(path, 'rb') as f:
            print(f'##### {path}')
            print(disassemble(f.read()))
