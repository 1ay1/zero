#!/usr/bin/env python3
"""One tab on two terminals of different sizes, beside tmux.

A 180x50 terminal and a 100x30 one show the same tab: what a key, a turn of
the wheel and a flood cost on each, and how often going from one to the other
resizes the program. The second program prints its whole history anew at each
new size, as TUIs that live in the scrollback do.
Usage:
    tools/shared_bench.py [--runs=N] [name=path/to/zero ...]
"""
import fcntl, os, pty, select, statistics, struct, subprocess, sys, termios, time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fullscreen_bench import Tool

UP, DOWN = b"\x1b[<64;10;5M", b"\x1b[<65;10;5M"
APP = r'''
import fcntl, os, signal, struct, sys, termios, textwrap, time
log = open(sys.argv[1], "a", buffering=1)
text = [f"P{k}: " + " ".join(f"w{k * 31 + j}" for j in range(6 + k % 40)) for k in range(100, 1600)]
def draw(*_):
    cols = struct.unpack("HHHH", fcntl.ioctl(1, termios.TIOCGWINSZ, b"\0" * 8))[1]
    s = "\x1b[?2026h\x1b[2J\x1b[3J\x1b[H" + "".join("| " + "\r\n| ".join(textwrap.wrap(p, cols - 4)) + "\r\n\r\n" for p in text) + "READY> \x1b[?2026l"
    os.write(1, s.encode()) if len(s) < 4096 else sys.stdout.buffer.write(s.encode())
    sys.stdout.flush()
    log.write(f"{cols}\n")
signal.signal(signal.SIGWINCH, draw)
draw()
while True: time.sleep(1)
'''


class Pair:
    def __init__(self, name, path):
        self.a = Tool(name, path)
        self.zero = path
        pump([self.a.fd], 0.5)
        pid, fd = pty.fork()
        if pid == 0:
            argv = [path, "open", "bench"] if path else ["tmux", "-f", self.a.d + "/conf", "attach"]
            os.execvpe(argv[0], argv, self.a.env)
        self.pid, self.b = pid, fd
        fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
        self.fds = [self.a.fd, fd]
        self.pump(0.6)
        self.ps = self.a.procs()

    def pump(self, quiet=0.1, limit=10):
        return pump(self.fds, quiet, limit)

    def close(self):
        os.close(self.b)
        self.a.close()
        try:
            os.waitpid(self.pid, 0)
        except OSError:
            pass


def pump(fds, quiet=0.1, limit=10):
    """Until both are quiet: per terminal its bytes, when the first and the last came."""
    out = [[0, None, None] for _ in fds]
    t0 = last = time.monotonic()
    while (now := time.monotonic()) - t0 < limit and now - last < quiet:
        for fd in select.select(fds, [], [], min(quiet, 0.02))[0]:
            try:
                b = os.read(fd, 1 << 16)
            except OSError:
                return out
            last = time.monotonic()
            o = out[fds.index(fd)]
            o[0] += len(b)
            o[1] = o[1] or last
            o[2] = last
            if b"\x1b[6n" in b: os.write(fd, b"\x1b[1;1R")
            if b"\x1b[c" in b: os.write(fd, b"\x1b[?62;22c")
    return out


def measure(p):
    r, med = {}, statistics.median
    a, b = p.fds
    back = b"\x1b" if p.zero else b"q"

    def turns(name, n, quiet):
        """The wheel, one terminal then the other: how soon each shows it, all that is sent for it."""
        ms, by, idle = [], [], []
        for k in range(n):
            fd = p.fds[k % 2]
            s = time.monotonic()
            os.write(fd, UP)
            o = p.pump(quiet, 5)
            if o[k % 2][2]: ms.append((o[k % 2][2] - s) * 1000)
            by.append(o[0][0] + o[1][0])
            idle.append(o[1 - k % 2][0])
            p.pump(0.9, 0.9)  # (both used at once is another matter: zero holds the size still then)
        r[name + ": wheel, turn about (ms to settle)"] = med(ms) if ms else float("nan")
        r[name + ": wheel, turn about (KB, both)"] = med(by) / 1024
        r[name + ": ...of it, to the one not touched (KB)"] = med(idle) / 1024
        # staying on one: every turn after the first
        os.write(b, UP)
        p.pump(quiet, 5)
        ms = []
        for k in range(20):
            s = time.monotonic()
            os.write(b, UP)
            o = p.pump(0.05, 5)
            if o[1][2]: ms.append((o[1][2] - s) * 1000)
        r[name + ": wheel, on one (ms)"] = med(ms) if ms else float("nan")

    os.write(a, b"for i in $(seq 1 3000); do echo \"line $i of a log with some words on it, as logs have, wide enough to pass the small one's edge at a hundred columns\"; done\r")
    p.pump(0.4)
    here, there = [], []
    for k in range(120):
        s = time.monotonic()
        os.write(a, b"abcdefghij"[k % 10:k % 10 + 1])
        o = p.pump(0.012, 1)
        if o[0][1]: here.append((o[0][1] - s) * 1000)
        if o[1][1]: there.append((o[1][1] - s) * 1000)
        if k % 40 == 39:
            os.write(a, b"\x15")
            p.pump(0.06)
    r["shell: a key, where it's typed (ms)"], r["shell: a key, on the other (ms)"] = med(here), med(there)
    p.pump(0.3)
    turns("shell", 16, 0.12)
    for fd in p.fds if p.zero else p.fds[:1]:  # (tmux has one copy mode for both)
        os.write(fd, back)
        p.pump(0.2)
    p.pump(1, 1)
    mark = p.a.d + "/done"
    c0, s = p.a.cpu(p.ps), time.monotonic()
    os.write(a, f"seq 1 300000; touch {mark}\r".encode())
    n = [0, 0]
    while not os.path.exists(mark) and time.monotonic() - s < 30:
        o = p.pump(0.002, 0.02)
        n[0] += o[0][0]
        n[1] += o[1][0]
    r["shell: a flood (ms)"], r["shell: a flood (ms cpu)"], r["shell: a flood (KB, the other)"] = (time.monotonic() - s) * 1000, p.a.cpu(p.ps) - c0, n[1] / 1024
    p.pump(0.4)
    # a program that prints everything anew at each size
    log = p.a.d + "/sizes"
    open(p.a.d + "/app.py", "w").write(APP)
    os.write(a, f"clear; exec python3 {p.a.d}/app.py {log}\r".encode())
    p.pump(0.8)
    was, c0 = len(open(log).readlines()), p.a.cpu(p.ps)
    turns("reprints", 12, 0.25)
    r["reprints: resizes in 12 turns"] = len(open(log).readlines()) - was
    r["reprints: a turn (ms cpu)"] = (p.a.cpu(p.ps) - c0) / 12
    return r


def main():
    runs = int(next((x.split("=", 1)[1] for x in sys.argv[1:] if x.startswith("--runs=")), "3"))
    tools = [x.split("=", 1) for x in sys.argv[1:] if not x.startswith("--") and "=" in x]
    tools = tools or [["zero", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "release", "zero")]]
    if subprocess.run(["sh", "-c", "command -v tmux"], capture_output=True).returncode == 0: tools.append(["tmux", None])
    res = {n: [] for n, _ in tools}
    for _ in range(runs):
        for name, path in tools:
            p = Pair(name, path)
            try:
                res[name].append(measure(p))
            finally:
                p.close()
    print(f"{'':46}" + "".join(f"{n:>11}" for n, _ in tools))
    for k in res[tools[0][0]][0]:
        row = [statistics.median(r[k] for r in res[n]) for n, _ in tools]
        print(f"{k:46}" + "".join(f"{v:11.0f}" if v >= 100 else f"{v:11.2f}" for v in row))


if __name__ == "__main__":
    main()
