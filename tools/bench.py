#!/usr/bin/env python3
"""zero's benchmark: the multiplexer, measured the way you feel it.

A fake terminal (a pty it drains as fast as it can, never emulating) runs
each tool -- a plain shell, zero, tmux -- and measures:

  throughput  `cat` of a big file: time until the last byte reaches the
              terminal (what you wait for), and bytes the terminal got
  latency     a keystroke to its echo arriving back, p50 / p99

Every tool runs isolated (its own socket in a temp dir): never the user's
own zero server or tmux. Usage: tools/bench.py [MB] [--only zero,tmux,plain]
"""
import os, pty, select, signal, statistics, subprocess, sys, tempfile, time

COLS, ROWS = 120, 40
ZERO = os.environ.get("ZERO_BIN", os.path.join(os.path.dirname(__file__), "..", "build", "release", "zero"))


def spawn(argv, env):
    pid, fd = pty.fork()
    if pid == 0:
        os.execvpe(argv[0], argv, env)
    import fcntl, struct, termios
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))
    return pid, fd


def drain(fd, until, timeout, answer=True):
    """Read until `until` (bytes) is seen or `timeout`; answer the queries a
    terminal would (cursor position, device attributes) so tools don't wait."""
    got, n, end = b"", 0, time.monotonic() + timeout
    while time.monotonic() < end:
        r, _, _ = select.select([fd], [], [], 0.05)
        if not r:
            continue
        try:
            chunk = os.read(fd, 1 << 20)
        except OSError:
            break
        n += len(chunk)
        if answer:
            if b"\x1b[6n" in chunk:
                os.write(fd, b"\x1b[%d;1R" % ROWS)
            if b"\x1b[c" in chunk or b"\x1b[0c" in chunk:
                os.write(fd, b"\x1b[?62;22c")
        got = (got + chunk)[-4096:]
        if until and until in got:
            return True, n
    return False, n


def run(name, argv, env, path, mb, keys):
    pid, fd = spawn(argv, env)
    try:
        if not drain(fd, b"$", 15)[0]:  # (tmux doesn't draw a trailing space)
            return name, None, None, None
        drain(fd, None, 0.5)
        # throughput: the file, then a marker the typed line can't contain
        os.write(fd, b"cat %s; printf 'ZB%%sDONE\\n' X\r" % path.encode())
        t0 = time.monotonic()
        ok, nbytes = drain(fd, b"ZBXDONE", 300)
        took = time.monotonic() - t0
        if not ok:
            return name, None, None, None
        drain(fd, None, 0.5)
        # latency: a key, its echo back (the shell's line editor echoes it)
        lat = []
        for i in range(keys):
            ch = b"abcdefghij"[i % 10:i % 10 + 1]
            t = time.monotonic()
            os.write(fd, ch)
            r, _, _ = select.select([fd], [], [], 2)
            if r:
                os.read(fd, 65536)
                lat.append((time.monotonic() - t) * 1e6)
            if i % 40 == 39:
                os.write(fd, b"\x15")  # ^U: clear the line
                drain(fd, None, 0.05)
            time.sleep(0.002)
        return name, took, nbytes, lat
    finally:
        os.kill(pid, signal.SIGKILL)
        os.waitpid(pid, 0)
        os.close(fd)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    only = next((a.split("=", 1)[1] for a in sys.argv[1:] if a.startswith("--only=")), "plain,zero,tmux").split(",")
    mb = int(args[0]) if args else 64
    keys = 300
    tmp = tempfile.mkdtemp(prefix="zero-bench-")
    path = os.path.join(tmp, "big.txt")
    with open(path, "w") as f:  # a build log's worth: colours, long and short lines, unicode
        line = 0
        while f.tell() < mb << 20:
            line += 1
            f.write("\x1b[32m[%6d]\x1b[0m compiling src/module_%d.cpp \u2192 obj/%d.o \x1b[2m(%d ms)\x1b[0m %s\n"
                    % (line, line % 97, line, line % 900, "x" * (line % 60)))
    size = os.path.getsize(path)
    base = {"PATH": os.environ["PATH"], "TERM": "xterm-256color", "HOME": tmp, "SHELL": "/bin/sh",
            "PS1": "$ ", "ENV": "", "LANG": "C.UTF-8"}
    tools = {
        "plain": (["/bin/sh"], base),
        "zero": ([ZERO, "open", "bench"], dict(base, **{k: v for k, v in os.environ.items() if k.startswith("ZERO_") and k != "ZERO_BIN"},
                                               ZERO_SOCKET=os.path.join(tmp, "zsock"), ZERO_STATE="")),
        "tmux": (["tmux", "-L", "zero-bench-" + str(os.getpid()), "-f", "/dev/null", "new-session", "/bin/sh"], base),
    }
    print(f"{size / 2**20:.0f} MB of build-log output, {COLS}x{ROWS}, {keys} keystrokes\n")
    print(f"{'':6} {'cat':>9} {'MB/s':>8} {'bytes to terminal':>18} {'key p50':>9} {'key p99':>9}")
    for name in only:
        argv, env = tools[name]
        _, took, nbytes, lat = run(name, argv, env, path, mb, keys)
        if took is None:
            print(f"{name:6} (failed)")
            continue
        lat.sort()
        p50 = statistics.median(lat)
        p99 = lat[int(len(lat) * 0.99) - 1]
        print(f"{name:6} {took * 1000:8.0f}ms {size / took / 2**20:8.0f} {nbytes / 2**20:16.1f}MB {p50:8.0f}us {p99:8.0f}us")
    subprocess.run(["tmux", "-L", "zero-bench-" + str(os.getpid()), "kill-server"], capture_output=True)
    # zero's bench server: by the pid its socket names, never by name
    for p in os.listdir("/proc"):
        if p.isdigit():
            try:
                if (os.path.join(tmp, "zsock")).encode() in open(f"/proc/{p}/environ", "rb").read():
                    os.kill(int(p), signal.SIGKILL)
            except OSError:
                pass


if __name__ == "__main__":
    main()
