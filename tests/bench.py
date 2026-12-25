"""Run with absolute paths or executable names. Median and nearest-rank p95 in ms."""
import os
import random
import statistics
import sys
import tempfile
import time

flags = {'fish': ['-N'], 'zsh': ['-f'], 'bash': ['--norc', '--noprofile']}
cases = {'startup': 'true', 'builtin': 'true;' * 600,
         'pipeline': 'echo ok | cat;' * 10, 'lookup': 'type cat >/dev/null;' * 400}
rng = random.Random(17)
shells = [os.path.abspath(p) if '/' in p else p for p in sys.argv[1:]]
with tempfile.TemporaryDirectory() as home:
    os.chdir(home)
    env = dict(HOME=home, PATH='/usr/bin:/bin', LC_ALL='C')
    for name, script in cases.items():
        samples = {exe: [] for exe in shells}
        for round_id in range(42):
            rng.shuffle(shells)
            for exe in shells:
                cmd = [exe, *flags.get(os.path.basename(exe), []), '-c', script]
                start = time.perf_counter_ns()
                pid = os.posix_spawnp(exe, cmd, env, file_actions=[
                    (os.POSIX_SPAWN_OPEN, 1, '/dev/null', os.O_WRONLY, 0)])
                _, status, usage = os.wait4(pid, 0)
                ms = (time.perf_counter_ns() - start) / 1e6
                if status:
                    raise RuntimeError((cmd[0], name, status))
                if round_id:
                    samples[exe].append((ms, usage.ru_maxrss))
        for exe, values in samples.items():
            timings, rss = zip(*values)
            print(exe, name, round(statistics.median(timings), 3),
                  round(sorted(timings)[38], 3), max(rss), flush=True)
