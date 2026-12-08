"""One line per pass of a capture's frame: analyze.py capture.txt [frame] [--geometry]"""
import re
import sys

args = [a for a in sys.argv[1:] if not a.startswith("--")]
frame = int(args[1]) if len(args) > 1 else 0
geometry = "--geometry" in sys.argv
current, passes, last = 0, [], None
ids = {}

for line in open(args[0]):
    if line.startswith("=== PRESENT"):
        current, last = current + 1, None
    elif line.startswith("["):
        last = None
        if current == frame and "CLEAR_DEPTH" not in line and (geometry or "] GEOMETRY" not in line):
            head = re.sub(r" ctx=\S+", "", line.strip())
            last = [head, []]
            passes.append(last)
    elif line.startswith("CB "):
        break
    elif last:
        m = re.match(r"\s+(rt|depth|t|u)(\d+) res=(\S+) (\d+)x(\d+) fmt=(\d+)", line)
        if m:
            kind, slot, res, w, h, fmt = m.groups()
            name = ids.setdefault(res, f"R{len(ids)}")
            last[1].append(f"{kind}{slot}={name}:{w}x{h}f{fmt}")

for head, views in passes:
    print(head, " ".join(views))
