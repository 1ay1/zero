#!/usr/bin/env python3
"""A short drive of the real zero binary in a pty, for platforms the full
end-to-end suite (tests/e2e.cpp, Linux-only: it reads /proc) doesn't run on.
Starts a server and a window, runs a command in its shell, detaches,
reattaches to the same running shell, closes it. Its own socket and HOME:
never the user's zero. Usage: tools/smoke.py path/to/zero"""
import os, pty, re, select, shutil, signal, subprocess, sys, tempfile, time

zero = os.path.abspath(sys.argv[1])
home = tempfile.mkdtemp(prefix="zero-smoke-")
env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "TERM": "xterm-256color", "HOME": home, "SHELL": "/bin/sh",
       "PS1": "$ ", "ENV": "", "ZERO_SOCKET": f"{home}/sock", "ZERO_STATE": "", "ZERO_NO_TOUR": "1", "LANG": "en_US.UTF-8"}
fails = []


def window(script, seconds, name="smoke"):
    pid, fd = pty.fork()
    if pid == 0:
        os.execve(zero, [zero, "open", name], env)
    import fcntl, struct, termios
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
    out, start, i = b"", time.monotonic(), 0
    while time.monotonic() - start < seconds:
        if select.select([fd], [], [], 0.05)[0]:
            try:
                chunk = os.read(fd, 65536)
            except OSError:
                break
            if b"\x1b[6n" in chunk:
                os.write(fd, b"\x1b[3;1R")  # where the cursor is
            out += chunk
        if i < len(script) and time.monotonic() - start > script[i][0]:
            os.write(fd, script[i][1])
            i += 1
    try:
        os.kill(pid, signal.SIGKILL)
    except OSError:
        pass
    os.waitpid(pid, 0)
    return out


def check(ok, what):
    print(("ok   " if ok else "FAIL ") + what)
    if not ok:
        fails.append(what)


try:
    a = window([(2.0, b"echo SMOKE-$((6*7)) PID-$$\r"), (3.5, b"\x02d")], 5.0)
    check(b"SMOKE-42" in a, "a window opens and its shell runs a command")
    pid = re.findall(rb"PID-(\d+)", a)
    check(b"zero" in a and b"\x1b[?1049l" not in a[:200], "the bar is drawn inline")
    b = window([(2.0, b"echo AGAIN PID-$$\r"), (3.5, b"\x02d")], 5.0)
    again = re.findall(rb"AGAIN PID-(\d+)", b)
    check(bool(pid) and bool(again) and pid[-1] == again[-1], "reattaching finds the same running shell")
    subprocess.run([zero, "close", "smoke"], env=env, timeout=10, capture_output=True)
    ls = subprocess.run([zero, "ls"], env=env, timeout=10, capture_output=True, text=True).stdout
    check("smoke" not in ls, "zero close closes it")
    # a busy tab closed from the bar: the bar asks (not the menu); n keeps it, y closes it
    c = window([(2.0, b"sleep 30\r"), (3.0, b"\x02x"), (4.0, b"n"), (5.0, b"\x02x"), (6.0, b"y")], 7.5, "ask")
    # (a window's only tab: Close or Cancel -- "keep running" needs another tab to stay in)
    check(b"is running" in c and b"Close" in c and b"Cancel" in c, "closing a busy tab: the bar asks")
    ls = subprocess.run([zero, "ls"], env=env, timeout=10, capture_output=True, text=True).stdout
    check("ask" not in ls, "and y closes it")
finally:
    subprocess.run([zero, "kill-server"], env=env, timeout=10, capture_output=True)
    shutil.rmtree(home, ignore_errors=True)
sys.exit(1 if fails else 0)
