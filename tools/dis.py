import sys,ctypes
from ctypes import *
d3d=windll.LoadLibrary('d3dcompiler_47.dll')
for p in sys.argv[1:]:
    data=open(p,'rb').read(); blob=c_void_p()
    hr=d3d.D3DDisassemble(data,c_size_t(len(data)),0,None,byref(blob))
    vt=cast(cast(blob,POINTER(c_void_p))[0],POINTER(c_void_p))
    gp=WINFUNCTYPE(c_void_p,c_void_p)(vt[3]); print(string_at(gp(blob)).decode('latin1'))
