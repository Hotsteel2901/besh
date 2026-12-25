"""Linux local PTY response timing. Pass paths to the Besh builds."""
import os, pty, select, signal, statistics, subprocess, sys, tempfile, time
from pathlib import Path

def response(fd,needle):
    start=time.monotonic()
    data=b""
    while time.monotonic()-start<3:
        if not select.select([fd],[],[],0.5)[0]: continue
        data+=os.read(fd,4096)
        if needle in data: return
    raise TimeoutError((needle, data[-200:]))

def drain(fd):
    while select.select([fd],[],[],.004)[0]: os.read(fd,65536)

def mem(pid):
    stats=dict(line.split(':',1) for line in Path(f'/proc/{pid}/status').read_text().splitlines())
    return int(stats['VmRSS'].split()[0]),int(stats['VmHWM'].split()[0]),len(list(Path(f'/proc/{pid}/fd').iterdir()))

for binary in sys.argv[1:]:
  binary=os.path.abspath(binary)
  with tempfile.TemporaryDirectory() as d:
    env=dict(PATH='/usr/bin:/bin',HOME=d,PS1='READY> ',TERM='xterm',LC_ALL='C')
    lines=['echo needle12345']+['echo other'+str(i) for i in range(1999)]
    Path(d,'.besh_history').write_text('\n'.join(lines)+'\n')
    Path(d,'.beshrc').write_text('complete -W "alpha beta gamma" demo\n')
    pid,fd=pty.fork()
    if not pid:
        os.chdir(d)
        os.execve(binary,[binary,'-i'],env)
    try:
        response(fd,b'READY> ')
        for label,setup,key,expected in [('key',b'echo ',b'Z',b'Z'),('suggest-2000',b'echo needl',b'e',b'12345'),('tab',b'demo al',b'\t',b'alpha')]:
            samples=[]
            for i in range(42):
                os.write(fd,b'\x15'+setup)
                drain(fd)
                start=time.perf_counter_ns()
                os.write(fd,key)
                response(fd,expected)
                elapsed=(time.perf_counter_ns()-start)/1e6
                if i: samples.append(elapsed)
                drain(fd)
            print(binary,label,'median/p95 ms',round(statistics.median(samples),4),round(sorted(samples)[38],4),flush=True)
    finally:
        os.kill(pid,signal.SIGKILL)
        os.waitpid(pid,0)
        os.close(fd)
    cmd='echo ready; read start; for i in {1..500}; do for j in {1..200}; do true; done; done; echo finish; read end'
    with subprocess.Popen([binary,'-c',cmd],cwd=d,env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE) as proc:
        assert proc.stdout.readline()==b'ready\n'
        a=mem(proc.pid)
        proc.stdin.write(b'go\n');proc.stdin.flush()
        assert proc.stdout.readline()==b'finish\n'
        b=mem(proc.pid)
        proc.communicate(b'done\n',timeout=4)
        print(binary,'100k true; RSS KiB, HWM KiB, FDs',a,b)
