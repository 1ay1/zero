#!/bin/sh
# Profile zero's server and client while a big cat streams through them.
# Isolated: its own socket, its own server, killed by pid. Output: perf
# reports in /tmp/zero-prof/{server,client}.txt
set -eu
D=/tmp/zero-prof
rm -rf "$D"; mkdir -p "$D"
python3 - "$D" <<'EOF'
import os, pty, select, signal, subprocess, sys, time, fcntl, struct, termios
d = sys.argv[1]
zero = os.path.abspath("build/release/zero")
with open(f"{d}/big.txt", "w") as f:
    i = 0
    while f.tell() < 64 << 20:
        i += 1
        f.write(f"\x1b[32m[{i:6}]\x1b[0m compiling src/module_{i%97}.cpp -> obj/{i}.o \x1b[2m({i%900} ms)\x1b[0m {'x'*(i%60)}\n")
env = {"PATH": os.environ["PATH"], "TERM": "xterm-256color", "HOME": d, "SHELL": "/bin/sh", "PS1": "$ ", "ENV": "",
       "ZERO_SOCKET": f"{d}/sock", "ZERO_STATE": "", "ZERO_NO_TOUR": "1"}
pid, fd = pty.fork()
if pid == 0:
    os.execvpe(zero, [zero, "open", "prof"], env)
fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 120, 0, 0))
def drain(until, t):
    got, end = b"", time.monotonic() + t
    while time.monotonic() < end:
        if select.select([fd], [], [], 0.05)[0]:
            try: c = os.read(fd, 1 << 20)
            except OSError: return False
            if b"\x1b[6n" in c: os.write(fd, b"\x1b[40;1R")
            got = (got + c)[-4096:]
            if until and until in got: return True
    return False
drain(b"$ ", 10); drain(None, 0.5)
def env_of(p):
    try: return open(f"/proc/{p}/environ", "rb").read(), open(f"/proc/{p}/cmdline", "rb").read()
    except OSError: return b"", b""
server = [p for p in os.listdir("/proc") if p.isdigit() and f"{d}/sock".encode() in env_of(p)[0] and b"server" in env_of(p)[1]][0]
procs = []
for name, p in (("server", server), ("client", str(pid))):
    # user-space cycles, flat: call graphs need perf_event_paranoid < 2
    procs.append(subprocess.Popen(["perf", "record", "-e", "cycles:u", "-F", "4000", "-p", p, "-o", f"{d}/{name}.data"],
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
time.sleep(0.5)
os.write(fd, f"cat {d}/big.txt; printf 'ZB%sDONE\\n' X\r".encode())
t = time.monotonic(); drain(b"ZBXDONE", 120); print(f"cat: {time.monotonic()-t:.3f}s")
for p in procs: p.send_signal(signal.SIGINT)
for p in procs: p.wait()
os.kill(pid, signal.SIGKILL); os.kill(int(server), signal.SIGKILL)
EOF
for n in server client; do
    perf report -i "$D/$n.data" --no-children --stdio --percent-limit 1.5 2>/dev/null | grep -v '^#' | grep -v '^$' | head -40 > "$D/$n.txt"
done
echo "reports: $D/server.txt $D/client.txt"
