import sys,re,ctypes,os,glob
from ctypes import wintypes
lines=open(sys.argv[1]).read().split('\n')
body=[l for l in lines]
# frame split
frame=0;ev=[];cur=None
for l in body:
    if l.startswith('CB '): break
    if l.startswith('=== PRESENT'): frame+=1;cur=None;continue
    if l.startswith('['):
        cur={'f':frame,'h':l,'r':[]};ev.append(cur)
    elif cur: cur['r'].append(l.strip())
f1=[e for e in ev if e['f']==1]
print('events per frame',[sum(e['f']==i for e in ev) for i in range(frame+1)])
def short(r):
    m=re.match(r'(\w+?\d+) res=0*(\w+) (\d+x\d+) fmt=(\d+)',r)
    return f"{m[1]}={m[2][-6:]}:{m[3]}/{m[4]}" if m else None
for e in f1:
    h=re.sub(r'ctx=\w+ ','',e['h']).replace('vertices','v').replace('instances','i').replace('viewport','vp')
    print(h,' '.join(filter(None,map(short,e['r']))))
