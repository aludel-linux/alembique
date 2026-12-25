#!/usr/bin/env python3
"""Starts the image and types commands from a file (one a line) at its console. tests/boot-drive.py WORKDIR FILE [SECONDS]
A line "reboot" waits for the next start. What the machine says goes to WORKDIR/console.log and, without the start-up, here."""
import os, pty, re, select, subprocess, sys, time
w, script, limit = sys.argv[1], open(sys.argv[2]).read().splitlines(), float(sys.argv[3]) if len(sys.argv) > 3 else 55
m, s = pty.openpty()
p = subprocess.Popen(["bash", os.path.join(os.path.dirname(os.path.abspath(__file__)), "../distro/boot.sh"), w], stdin=s, stdout=s, stderr=s, close_fds=True)
log, end, buf = open(w + "/console.log", "wb"), time.time() + limit, b""
def until(pat, what):
    global buf
    while True:
        x = re.search(pat, buf)
        if x:
            r, buf = buf[:x.end()], buf[x.end():]
            return r
        if time.time() > end or p.poll() is not None:
            print("\n!!! %s; the last lines:\n%s" % ("timed out waiting for " + what if p.poll() is None else "the machine is off", buf[-3000:].decode(errors="replace")))
            p.kill(); sys.exit(1)
        if select.select([m], [], [], 0.5)[0]:
            try: d = os.read(m, 65536)
            except OSError: d = b""
            log.write(d); log.flush(); buf += d
def start():
    t = time.time(); until(rb"(?:alm|aludel)[^\n]*[#] ", "the prompt")
    print("== prompt after %.1f s" % (time.time() - t), flush=True)
    os.write(m, b"bind 'set enable-bracketed-paste off'; PS1=; stty -echo cols 200; export NOCOLOR=1\n"); time.sleep(0.5)
start()
for i, c in enumerate(script):
    if not c.strip() or c.startswith("#"): continue
    if c == "reboot": os.write(m, b"reboot\n"); buf = b""; start(); continue
    os.write(m, (c + "; echo \"@@%d $?@@\"\n" % i).encode())
    o = until(rb"@@%d (\d+)@@" % i, c)
    print("$ " + c); print(re.sub(rb"\x1b\[[0-9;?]*[a-zA-Z]|\r", b"", o).decode(errors="replace").strip(), flush=True)
os.write(m, b"poweroff\n"); t = time.time()
while p.poll() is None and time.time() - t < 30:
    if select.select([m], [], [], 0.5)[0]:
        try: log.write(os.read(m, 65536))
        except OSError: break
print("== off" if p.poll() is not None or p.wait(3) is not None else "== would not switch off"); p.poll() is None and p.kill()
