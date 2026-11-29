"""Wait until the game has the focus, then create a trigger file in its folder."""
import ctypes, os, sys, time
from ctypes import wintypes
import re, subprocess


def pid_of(name):
    out = subprocess.run(['tasklist', '/fi', f'imagename eq {name}', '/fo', 'csv', '/nh'], capture_output=True, text=True).stdout
    m = re.search(r'"%s","(\d+)"' % re.escape(name), out, re.I)
    return int(m[1]) if m else None

pid = pid_of('ACS.exe') or sys.exit('ACS.exe is not running')
user32 = ctypes.windll.user32
held = 0
while held < 5:
    time.sleep(1)
    owner = wintypes.DWORD()
    user32.GetWindowThreadProcessId(user32.GetForegroundWindow(), ctypes.byref(owner))
    held = held + 1 if owner.value == pid else 0
path = os.path.join(os.environ.get('ACS_DIR', '.'), sys.argv[1])  # ACS_DIR: the game folder
with open(path, 'w') as trigger:
    trigger.write(sys.argv[2] if len(sys.argv) > 2 else '1')
print('armed', sys.argv[1], flush=True)
