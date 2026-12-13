#!/usr/bin/env python3
"""How long `zero` takes to come back after the server goes: killed (a crash,
a reboot: every window restored from the saved state) and restart-server (an
upgrade: the server hands over to a new one). Windows full of output, so the
saved state is the size of a real one. Its own socket and HOME, never yours.

    tools/restore_bench.py path/to/zero [windows] [lines-per-window] [runs]

Prints, per scenario, the median of `runs`:
  bar    the bar is on screen (zero answers)
  text   the tab's last line of output is on screen (it's all back)
and, with two terminals open through restart-server, when typing echoes
again in both. ZERO_TRACE_START=1 adds the server's own timeline.
"""
import os, pty, select, signal, statistics, subprocess, sys, tempfile, time, fcntl, struct, termios, shutil

zero = os.path.abspath(sys.argv[1])
windows = int(sys.argv[2]) if len(sys.argv) > 2 else 20
lines = int(sys.argv[3]) if len(sys.argv) > 3 else 3000
runs = int(sys.argv[4]) if len(sys.argv) > 4 else 3

home = tempfile.mkdtemp(prefix="zero-restore-")
env = {"PATH": "/usr/bin:/bin", "TERM": "xterm-256color", "HOME": home, "SHELL": "/bin/sh", "ENV": "",
       "ZERO_SOCKET": f"{home}/sock", "ZERO_NO_TOUR": "1", "LANG": "C.UTF-8", "PS1": "$ "}
if os.environ.get("ZERO_TRACE_START"):  # the server's own timings (start, hand-off steps, slow updates), printed at the end
    env["ZERO_TRACE_START"] = "1"
os.makedirs(f"{home}/.config/zero", exist_ok=True)
with open(f"{home}/.config/zero/zero.vibe", "w") as f:
    f.write("tabs {\n  shell sh\n}\n")


def run(*args, timeout=20):
    return subprocess.run([zero, *args], env=env, capture_output=True, text=True, timeout=timeout, cwd=home)


def server_pids():
    out = []
    for p in os.listdir("/proc"):
        if not p.isdigit():
            continue
        try:
            with open(f"/proc/{p}/environ", "rb") as f:
                e = f.read()
            with open(f"/proc/{p}/cmdline", "rb") as f:
                cmd = f.read()
        except OSError:
            continue
        if f"ZERO_SOCKET={home}/sock".encode() + b"\0" in e and b"server" in cmd:
            out.append(int(p))
    return out


def kill_everything():
    """The server and every shell it started: what a reboot leaves."""
    for p in os.listdir("/proc"):
        if not p.isdigit() or int(p) == os.getpid():
            continue
        try:
            with open(f"/proc/{p}/environ", "rb") as f:
                if f"ZERO_SOCKET={home}/sock".encode() + b"\0" in f.read():
                    os.kill(int(p), signal.SIGKILL)
        except OSError:
            pass
    time.sleep(0.2)


def attach(name, last):
    """Time to the bar, and to `last` on screen, for `zero open name`."""
    t0 = time.perf_counter()
    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(home)
        os.execve(zero, [zero, "open", name], env)
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
    out, bar, text = b"", None, None
    while time.perf_counter() - t0 < 15 and (bar is None or text is None):
        if select.select([fd], [], [], 0.002)[0]:
            try:
                c = os.read(fd, 1 << 20)
            except OSError:
                break
            if b"\x1b[6n" in c:
                os.write(fd, b"\x1b[3;1R")
            out += c
            now = time.perf_counter() - t0
            if bar is None and "⚡".encode() in out:
                bar = now
            if text is None and last.encode() in out:
                text = now
    os.write(fd, b"\x02d")  # detach
    time.sleep(0.05)
    os.kill(pid, signal.SIGKILL)
    os.waitpid(pid, 0)
    os.close(fd)
    return bar, text


def ms(x):
    return "  never" if x is None else f"{x * 1000:7.1f}"


class Term:
    """An open terminal running `zero open name`, read as it goes."""
    def __init__(self, name):
        self.pid, self.fd = pty.fork()
        if self.pid == 0:
            os.chdir(home)
            os.execve(zero, [zero, "open", name], env)
        fcntl.ioctl(self.fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
        self.out = bytearray()

    def pump(self, secs):
        end = time.perf_counter() + secs
        while time.perf_counter() < end:
            if select.select([self.fd], [], [], 0.002)[0]:
                try:
                    c = os.read(self.fd, 1 << 20)
                except OSError:
                    return
                if b"\x1b[6n" in c:
                    os.write(self.fd, b"\x1b[3;1R")
                self.out += c

    def until(self, what, secs):
        # (only the new bytes, and a little before them, are searched: scanning
        # the whole buffer every read made the harness itself quadratic)
        t0 = time.perf_counter()
        seen = max(0, len(self.out) - len(what))
        while time.perf_counter() - t0 < secs:
            self.pump(0.002)
            if what in self.out[seen:]:
                return time.perf_counter() - t0
            seen = max(seen, len(self.out) - len(what))
        return None

    def close(self):
        os.kill(self.pid, signal.SIGKILL)
        os.waitpid(self.pid, 0)
        os.close(self.fd)


def restart_with_terminals(n=2):
    """restart-server while n terminals show windows: how long until typing
    in each one echoes again (the worst of them)."""
    ts = [Term(f"w{k}") for k in range(n)]
    for t in ts:
        t.until("⚡".encode(), 5)
    for t in ts:
        t.pump(0.3)
    t0 = time.perf_counter()
    subprocess.Popen([zero, "restart-server"], env=env, cwd=home, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    worst = 0.0
    for k, t in enumerate(ts):
        mark = f"BACK{k}x{int(t0 * 1000) % 100000}"
        got = None
        # type until it echoes: a key the moment it's back is a key that works
        while time.perf_counter() - t0 < 10 and got is None:
            os.write(t.fd, f"echo {mark}\r".encode())
            if t.until((mark + "\r\n").encode(), 0.05) is not None:
                got = time.perf_counter() - t0
        worst = max(worst, got if got is not None else 99)
    for t in ts:
        t.close()
    return worst


# the windows, full of output, saved
script = f"seq 1 {lines} | sed 's/.*/$W line & of {lines} ..................../'; exec sh"
for w in range(windows):
    r = run("new", "-d", f"w{w}", "--", "sh", "-c", script.replace("$W", f"w{w}"))
    if r.returncode:
        print(r.stdout, r.stderr)
time.sleep(1.5)
state = f"{home}/sock.state"
size, same = -1, 0
for _ in range(120):  # saved, and settled (the same size three looks running)
    s = os.path.getsize(state) if os.path.exists(state) else 0
    same = same + 1 if s == size and s > 0 else 0
    if same >= 3:
        break
    size = s
    time.sleep(0.5)
print(f"{windows} windows x {lines} lines: saved state {size / 1e6:.1f} MB")

last = f"w0 line {lines} of {lines}"
results = {"warm": [], "killed": [], "restart-server": []}
typing = []
for _ in range(runs):
    # each from a settled server (a restart right on top of a crash's
    # restore -- thirty new shells starting -- measures neither)
    typing.append(restart_with_terminals())
    time.sleep(0.5)
    results["warm"].append(attach("w0", last))
    t0 = time.perf_counter()
    r = run("restart-server", timeout=30)
    took = time.perf_counter() - t0
    results["restart-server"].append(attach("w0", last))
    print(f"  (restart-server itself: {took * 1000:.0f} ms)")
    kill_everything()
    results["killed"].append(attach("w0", last))
    time.sleep(1.0)

for k, v in results.items():
    bars = [b for b, _ in v if b is not None]
    texts = [t for _, t in v if t is not None]
    print(f"{k:15s} bar {ms(statistics.median(bars) if bars else None)} ms   text {ms(statistics.median(texts) if texts else None)} ms")
print(f"restart-server with 2 terminals open: typing works again after {ms(statistics.median(typing))} ms (worst terminal)")

kill_everything()
if os.environ.get("ZERO_TRACE_START") and os.path.exists(f"{home}/sock.log"):
    print("".join(l for l in open(f"{home}/sock.log") if "window(s) in" in l or "slow update" in l or "] " in l or "built in" in l), end="")
shutil.rmtree(home, ignore_errors=True)
