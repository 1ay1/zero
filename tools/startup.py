#!/usr/bin/env python3
"""How long `zero` takes to show its bar: cold (no server yet: it starts one)
and warm (a server is up). Its own socket and HOME, never yours.
    tools/startup.py path/to/zero [runs]"""
import os, pty, select, signal, statistics, subprocess, sys, tempfile, time, fcntl, struct, termios, shutil

zero = os.path.abspath(sys.argv[1])
runs = int(sys.argv[2]) if len(sys.argv) > 2 else 10


def first_bar(env):
    t0 = time.perf_counter()
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(zero, [zero, "open", "s"], env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 100, 0, 0))
    out, took = b"", None
    while time.perf_counter() - t0 < 5:
        if select.select([fd], [], [], 0.002)[0]:
            try:
                c = os.read(fd, 65536)
            except OSError:
                break
            # (every one of them: zero asks twice, and waits for a terminal that owes it an answer)
            os.write(fd, b"\x1b[3;1R" * c.count(b"\x1b[6n"))
            out += c
            if "⚡".encode() in out:
                took = time.perf_counter() - t0
                break
    os.kill(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
    os.close(fd)
    return took


cold, warm = [], []
for _ in range(runs):
    home = tempfile.mkdtemp(prefix="zero-start-")
    env = {"PATH": "/usr/bin:/bin", "TERM": "xterm-256color", "HOME": home, "SHELL": "/bin/sh", "ENV": "",
           "ZERO_SOCKET": f"{home}/sock", "ZERO_STATE": "", "ZERO_NO_TOUR": "1", "LANG": "en_US.UTF-8"}
    cold.append(first_bar(env))
    warm.append(first_bar(env))
    subprocess.run([zero, "kill-server"], env=env, capture_output=True, timeout=10)
    shutil.rmtree(home, ignore_errors=True)
ms = lambda xs: statistics.median(x for x in xs if x is not None) * 1000
print(f"first bar: cold {ms(cold):.1f} ms, warm {ms(warm):.1f} ms (median of {runs})")
