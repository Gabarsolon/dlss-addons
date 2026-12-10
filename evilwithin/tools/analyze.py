"""Summarise a capture: analyze.py <events.txt> [frame] [--from N] [--to N].

Consecutive geometry draws with the same target set collapse to one line; fullscreen
draws, dispatches, copies and clears are listed with their bindings.
"""
import re
import sys


def parse(path):
    frames, frame, current = [], [], None
    with open(path) as f:
        for line in f:
            if line.startswith('=== PRESENT'):
                frames.append(frame)
                frame, current = [], None
            elif line.startswith('['):
                current = {'head': line.rstrip(), 'id': int(line[1:line.index(']')]), 'binds': []}
                frame.append(current)
            elif line.startswith('CB event='):
                break
            elif current is not None and line.startswith('    '):
                current['binds'].append(line.strip())
    frames.append(frame)
    return frames


def short(bind):
    bind = re.sub(r'res=0+([0-9A-F]+)', lambda m: 'res=' + m[1][-6:], bind)
    return re.sub(r' (mips|array|samples)=1\b', '', bind)


def main():
    args = sys.argv[1:]
    lo = int(args[args.index('--from') + 1]) if '--from' in args else 0
    hi = int(args[args.index('--to') + 1]) if '--to' in args else 10 ** 9
    frames = parse(args[0])
    index = int(args[1]) if len(args) > 1 and args[1].isdigit() else 1
    print('frames', [len(f) for f in frames])

    run = None

    def flush():
        nonlocal run
        if run:
            print(f"[{run['first']}-{run['last']}] {run['count']} geometry draws targets={run['targets']} vp={run['vp']}"
                  f" ps={len(run['ps'])} | {' ; '.join(run['out'])}")
        run = None

    for event in frames[index]:
        if not lo <= event['id'] <= hi:
            continue
        head = event['head']
        geometry = re.match(r'\[\d+\] (INDEXED|DRAW|INDIRECT)( FULLSCREEN)?', head)
        if geometry and not geometry[2]:
            targets = re.search(r'targets=(\w+)', head)[1]
            if not run or run['targets'] != targets:
                flush()
                run = {'first': event['id'], 'targets': targets, 'count': 0, 'ps': set(), 'out': [],
                       'vp': head.split('vp=')[1]}
            run['last'] = event['id']
            run['count'] += 1
            run['ps'].add(re.search(r' ps=(\w+)', head)[1])
            if not run['out']:
                run['out'] = [short(b).replace(' mips=1', '') for b in event['binds'] if b.startswith(('rt', 'depth'))]
            continue
        flush()
        print(re.sub(r'ctx=\w+ ', '', head))
        for bind in event['binds']:
            if not bind.startswith(('vcb', 'pcb', 'ccb')):
                print('      ' + short(bind))
    flush()


if __name__ == '__main__':
    main()
