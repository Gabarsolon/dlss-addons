"""Run the add-on's performance test and sample the graphics card's load during each step."""
import os, subprocess, sys, time

here = os.path.dirname(os.path.abspath(__file__))
log = os.path.join(os.environ.get('ACS_DIR', '.'), 'acsdlss.log')  # ACS_DIR: the game folder
start = os.path.getsize(log)
subprocess.run([sys.executable, '-u', os.path.join(here, 'arm.py'), 'run_perf'], check=True, cwd=here)

samples, seen, until = [], 0, time.time() + 600
while time.time() < until:
    with open(log, 'rb') as file:
        file.seek(start)
        lines = [l for l in file.read().decode(errors='replace').splitlines() if l.startswith('perf test:')]
    results = [l for l in lines if ' fps ' in l]
    if len(results) > seen:
        # the last 3 s before a result line are the counted ones
        recent = [s for t, s in samples if t > time.time() - 3.0]
        if recent:
            load, power = (sum(v) / len(v) for v in zip(*recent))
            print(results[-1][11:], '| card load %.0f%% %.0f W' % (load, power), flush=True)
        seen = len(results)
    if lines and lines[-1].endswith('done'):
        break
    if lines:
        out = subprocess.run(['nvidia-smi', '--query-gpu=utilization.gpu,power.draw', '--format=csv,noheader,nounits'],
                             capture_output=True, text=True).stdout.split(',')
        samples.append((time.time(), (float(out[0]), float(out[1]))))
    time.sleep(0.25)
