#!/usr/bin/env python3
"""Where a keystroke's time goes, stage by stage. Drives zero in a pty (its
own socket: never your zero), types keys one at a time like tools/bench.py,
and lines its own clock up with zero's probes (ZERO_LAT_LOG, sys::lat).

    tools/latency.py [path/to/zero] [keys]
"""
import os, pty, select, signal, statistics, subprocess, sys, tempfile, time, glob

zero = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/release/zero")
N = int(sys.argv[2]) if len(sys.argv) > 2 else 400
tmp = tempfile.mkdtemp(prefix="zero-lat-")
env = {"PATH": os.environ["PATH"], "TERM": "xterm-256color", "HOME": tmp, "SHELL": "/bin/sh", "PS1": "$ ", "ENV": "",
       "LANG": "C.UTF-8", "ZERO_SOCKET": f"{tmp}/sock", "ZERO_STATE": "", "ZERO_NO_TOUR": "1", "ZERO_LAT_LOG": tmp,
       **{k: v for k, v in os.environ.items() if k.startswith("ZERO_NO")}}
pid, fd = pty.fork()
if pid == 0:
    os.execve(zero, [zero, "open", "lat"], env)
import fcntl, struct, termios
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))


def drain(t, until=None):
    got, end = b"", time.monotonic() + t
    while time.monotonic() < end:
        if select.select([fd], [], [], 0.02)[0]:
            try:
                c = os.read(fd, 1 << 16)
            except OSError:
                return got
            os.write(fd, b"\x1b[40;1R" * c.count(b"\x1b[6n"))  # (each one asked)
            got += c
            if until and until in got:
                return got
    return got


drain(15, b"$ ")
drain(0.5)
mine = []  # (sent, echoed) in ns
for i in range(N):
    ch = b"abcdefghij"[i % 10:i % 10 + 1]
    t0 = time.monotonic_ns()
    os.write(fd, ch)
    if select.select([fd], [], [], 2)[0]:
        os.read(fd, 1 << 16)
        mine.append((t0, time.monotonic_ns()))
    if i % 40 == 39:
        os.write(fd, b"\x15")
        drain(0.03)
    time.sleep(0.002)
os.write(fd, b"\x02d")
drain(1.5)
subprocess.run([zero, "kill-server"], env=env, capture_output=True, timeout=10)
time.sleep(0.5)
try:
    os.kill(pid, signal.SIGKILL)
except OSError:
    pass

ev = []
for f in glob.glob(f"{tmp}/*.lat"):
    for l in open(f):
        tag, ns = l.split()
        ev.append((int(ns), tag))
ev.sort()
# per key: the first of each tag after it was sent and before its echo was read
stages = {}
for t0, t1 in mine:
    seen = {}
    for ns, tag in ev:
        if ns < t0: continue
        if ns > t1: break
        seen.setdefault(tag, ns)
    for tag, ns in seen.items():
        stages.setdefault(tag, []).append((ns - t0) / 1000)
    stages.setdefault("echo read", []).append((t1 - t0) / 1000)
print(f"{len(mine)} keys; median microseconds after the key was written:")
for tag, v in sorted(stages.items(), key=lambda kv: statistics.median(kv[1])):
    print(f"  {tag:12} {statistics.median(v):7.1f}   (seen in {len(v)} keys)")
