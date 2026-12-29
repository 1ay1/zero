#!/usr/bin/env python3
"""zero in fullscreen beside tmux: scrolling back, floods, frames, keys.

A fake terminal (a pty, 180x50) drives each tool with the same bytes and
counts what comes back, how soon, and the CPU the tool's own processes took
(from the scheduler, in nanoseconds: another program's load moves the times,
hardly the CPU). Isolated as tools/bench.py is: its own sockets and settings.
Usage:
    tools/fullscreen_bench.py [--runs=N] [name=path/to/zero ...]
With no names: build/release/zero. The tools take turns; medians are shown.
"""
import fcntl, os, pty, select, shutil, signal, statistics, struct, subprocess, sys, tempfile, termios, time

ROWS, COLS = 50, 180
UP = b"\x1b[<64;10;5M"
LINES = b"for i in $(seq 1 3000); do echo \"line $i of a log with some words on it, as logs have\"; done; echo EN''D\r"


class Tool:
    def __init__(self, name, path):
        self.name, self.d = name, tempfile.mkdtemp(prefix="zfs")
        env = {"PATH": os.environ["PATH"], "TERM": "xterm-256color", "HOME": self.d, "SHELL": "/bin/sh", "PS1": "$ ",
               "ENV": "", "LANG": "C.UTF-8", "ZERO_SOCKET": self.d + "/sock", "ZERO_STATE": "", "ZERO_NO_TOUR": "1", "TMUX_TMPDIR": self.d}
        self.env, self.zero = env, path
        if path:
            os.makedirs(self.d + "/.config/zero")
            open(self.d + "/.config/zero/zero.vibe", "w").write("general { mode fullscreen }\n")
            argv = [path, "open", "bench"]
        else:
            open(self.d + "/conf", "w").write("set -g mouse on\nset -g history-limit 10000\nset -g default-command /bin/sh\n")
            argv = ["tmux", "-f", self.d + "/conf", "new-session", "/bin/sh"]
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.execvpe(argv[0], argv, env)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", ROWS, COLS, 0, 0))

    def pump(self, quiet=0.15, limit=10.0, until=None):
        """Bytes until `quiet` s of silence (or `until` is seen), and when the last came."""
        out, now = b"", time.monotonic()
        end, last = now + limit, now
        while (now := time.monotonic()) < end:
            r, _, _ = select.select([self.fd], [], [], min(0.02, quiet))
            if r:
                try:
                    b = os.read(self.fd, 1 << 16)
                except OSError:
                    break
                out += b
                last = time.monotonic()
                if b"\x1b[6n" in b: os.write(self.fd, b"\x1b[1;1R")
                if b"\x1b[c" in b: os.write(self.fd, b"\x1b[?62;22c")
                if until and until in out[-4096 - len(b):]: break
            elif not until and now - last > quiet:
                break
        return out, last

    def send(self, b):
        os.write(self.fd, b)

    def procs(self):
        ps, want = [], (self.d.encode(), b"zero" if self.zero else b"tmux")
        for p in filter(str.isdigit, os.listdir("/proc")):
            try:
                if want[0] in open(f"/proc/{p}/environ", "rb").read() and want[1] in open(f"/proc/{p}/cmdline", "rb").read().split(b"\0")[0]:
                    ps.append(p)
            except OSError:
                pass
        return ps

    def cpu(self, ps):
        ns = 0
        for p in ps:
            try:
                for t in os.listdir(f"/proc/{p}/task"):
                    ns += int(open(f"/proc/{p}/task/{t}/schedstat").read().split()[0])
            except OSError:
                pass
        return ns / 1e6

    def split(self, side):
        if self.zero:
            self.send(b"\x01|" if side else b"\x01-")
        else:
            subprocess.run(["tmux", "split-window", "-h" if side else "-v", "/bin/sh"], env=self.env, check=True)
        self.pump(0.4)

    def one_pane(self):
        self.send(b"exit\r")
        self.pump(0.4)

    def close(self):
        ps = self.procs()
        os.kill(self.pid, signal.SIGKILL)
        os.waitpid(self.pid, 0)
        os.close(self.fd)
        for p in ps:
            try:
                os.kill(int(p), signal.SIGKILL)
            except OSError:
                pass
        shutil.rmtree(self.d, ignore_errors=True)


def measure(t):
    r = {}
    t.pump(0.6)
    t.send(LINES)
    t.pump(until=b"END", limit=20)
    t.pump(0.3)
    ps = t.procs()
    # keys, at a prompt
    lat = []
    for i in range(200):
        s = time.monotonic()
        t.send(b"abcdefghij"[i % 10:i % 10 + 1])
        if select.select([t.fd], [], [], 2)[0]:
            os.read(t.fd, 65536)
            lat.append((time.monotonic() - s) * 1e6)
        if i % 40 == 39:
            t.send(b"\x15")
            t.pump(0.05)
        time.sleep(0.002)
    lat.sort()
    r["a key, p50 (us)"], r["a key, p99 (us)"] = lat[len(lat) // 2], lat[int(len(lat) * 0.99) - 1]
    t.pump(0.2)
    # the wheel
    t.send(UP)
    t.pump(0.2)
    sizes, times = [], []
    c0 = t.cpu(ps)
    for _ in range(30):
        s = time.monotonic()
        t.send(UP)
        out, last = t.pump(0.06, 2)
        sizes.append(len(out))
        times.append((last - s) * 1000)
    r["a wheel turn (bytes)"], r["a wheel turn (ms)"] = statistics.median(sizes), statistics.median(times)
    r["a wheel turn (us cpu)"] = (t.cpu(ps) - c0) * 1000 / 30
    s, c0 = time.monotonic(), t.cpu(ps)
    t.send(UP * 100)
    out, last = t.pump(0.2, 5)
    r["100 turns at once (bytes)"], r["100 turns at once (ms)"] = len(out), (last - s) * 1000
    r["100 turns at once (ms cpu)"] = t.cpu(ps) - c0
    t.send(b"\x1b" if t.zero else b"q")
    t.pump(0.3)
    # floods: on the live screen, and while reading back
    for back in (False, True):
        mark = t.d + "/done"
        if os.path.exists(mark): os.unlink(mark)
        t.send(f"sleep 0.6; seq 1 400000; touch {mark}\r".encode())
        t.pump(0.1, 0.2)
        if back: t.send(UP * 5)
        t.pump(0.1, 0.35)
        c0, s, n = t.cpu(ps), time.monotonic(), 0
        while not os.path.exists(mark) and time.monotonic() - s < 40:
            n += len(t.pump(0.002, 0.02)[0])
        el = time.monotonic() - s
        n += len(t.pump(0.3, 5)[0])
        k = "a flood, reading back" if back else "a flood, live"
        r[k + " (ms)"], r[k + " (ms cpu)"], r[k + " (KB)"] = el * 1000, t.cpu(ps) - c0, n / 1024
        if back: t.send(b"\x1b" if t.zero else b"q")
        t.pump(0.3)
    # a line at a time at the bottom: alone, one frame over another, side by side
    slow = b"for i in $(seq 1 40); do echo \"line $i of a log with some words on it, as logs have\"; sleep 0.04; done\r"
    for name, side in (("one frame", None), ("stacked", False), ("side by side", True)):
        if side is not None:
            t.split(side)
            t.send(b"seq 1 100\r")
            t.pump(0.3)
        c0 = t.cpu(ps)
        t.send(slow)
        out, _ = t.pump(0.4, 8)
        r[f"a line, {name} (bytes)"] = len(out) / 40
        r[f"a line, {name} (us cpu)"] = (t.cpu(ps) - c0) * 1000 / 40
        if side is not None: t.one_pane()
    # frames side by side, both flooding what a terminal has to draw
    t.split(True)
    c0, s = t.cpu(ps), time.monotonic()
    t.send(b"seq 1 200000; echo EN''D\r")
    out, last = t.pump(until=b"END", limit=20)
    r["a flood beside a frame (ms)"], r["a flood beside a frame (ms cpu)"], r["a flood beside a frame (KB)"] = (last - s) * 1000, t.cpu(ps) - c0, len(out) / 1024
    return r


def main():
    runs = int(next((a.split("=", 1)[1] for a in sys.argv[1:] if a.startswith("--runs=")), "3"))
    named = [a.split("=", 1) for a in sys.argv[1:] if not a.startswith("--") and "=" in a]
    tools = named or [["zero", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "release", "zero")]]
    if shutil.which("tmux"): tools.append(["tmux", None])
    res = {n: [] for n, _ in tools}
    for _ in range(runs):
        for name, path in tools:
            t = Tool(name, path)
            try:
                res[name].append(measure(t))
            finally:
                t.close()
    print(f"{'':34}" + "".join(f"{n:>12}" for n, _ in tools))
    for k in res[tools[0][0]][0]:
        row = [statistics.median(r[k] for r in res[n]) for n, _ in tools]
        print(f"{k:34}" + "".join(f"{v:12.0f}" if v >= 10 else f"{v:12.2f}" for v in row))


if __name__ == "__main__":
    main()
