#!/usr/bin/env python3
"""In the container: the same configuration files and the same keys for a dispatch-conf program; prints what is left.
   dispatch.py PROGRAM [ARGUMENT...]"""
import os, pty, select, shutil, subprocess, sys, time
D = "/etc/lab.d"
def w(p, s, mode=0o644):
    os.makedirs(os.path.dirname(p), exist_ok=True); open(p, "w").write(s); os.chmod(p, mode)
base = "".join(f"line {i}\n" for i in range(12))
def put():
    shutil.rmtree(D, True); shutil.rmtree("/etc/config-archive", True)
    A = "/etc/config-archive" + D
    w(f"{D}/same", base); w(f"{D}/._cfg0000_same", base)                                   # nothing new
    w(f"{D}/cvs", "# $Header: a $\n" + base); w(f"{D}/._cfg0000_cvs", "# $Header: b $\n" + base)
    w(f"{D}/many", base); w(f"{D}/._cfg0000_many", base + "old\n"); w(f"{D}/._cfg0001_many", base + "new\n", 0o600)
    w(f"{D}/merge", base.replace("line 1\n", "mine\n")); w(f"{D}/._cfg0000_merge", base.replace("line 9\n", "theirs\n")); w(f"{A}/merge.dist", base); w(f"{A}/merge", base)
    w(f"{D}/clash", base.replace("line 5\n", "mine\n")); w(f"{D}/._cfg0000_clash", base.replace("line 5\n", "theirs\n")); w(f"{A}/clash.dist", base)
    w(f"{D}/zap", base); w(f"{D}/._cfg0000_zap", base + "x\n")
    w(f"{D}/leave", base); w(f"{D}/._cfg0000_leave", base + "x\n")
    w(f"{D}/toggle", base.replace("line 1\n", "mine\n")); w(f"{D}/._cfg0000_toggle", base.replace("line 9\n", "theirs\n")); w(f"{A}/toggle.dist", base)
    w(f"{D}/sub/dir file", base); w(f"{D}/sub/._cfg0003_dir file", base + "it's\n")
    w(f"{D}/new/._cfg0000_gone", "only new\n"); w(f"{D}/note", base); w(f"{D}/._cfg0000_note", "# more\n" + base)
    os.symlink("same", f"{D}/link"); w(f"{D}/._cfg0000_link", base + "file now\n")
keys = {"many": "u", "merge": "u", "clash": "u", "zap": "z", "leave": "n", "toggle": "tu", "dir file": "u", "gone": "u", "note": "hu", "link": "u"}
put(); extra = dict(PAGER="cat", TERM="linux")
pid, fd = pty.fork()
if not pid: os.environ.update(extra); os.execvp(sys.argv[1], sys.argv[1:])
seen = b""; end = time.time() + 20
while time.time() < end:
    if not select.select([fd], [], [], 1)[0]: continue
    try: b = os.read(fd, 4096)
    except OSError: break
    if not b: break
    seen += b
    if b"l look-merge: " in seen:
        name = [l for l in seen.decode(errors="replace").splitlines() if l.startswith(">> (")][-1].split(" -- ")[1].split("  (")[0].strip().rsplit("/", 1)[1]
        k = keys[name][0]; keys[name] = keys[name][1:] or keys[name]; seen = b""; os.write(fd, k.encode())
        if k == "h": time.sleep(.4); os.write(fd, b"x") # any key leaves the help
if time.time() >= end: os.kill(pid, 9)
code = os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1]); print("exit", code)
if code: print(seen.decode(errors="replace")[-1500:])
for top in (D, "/etc/config-archive"):
    for d, ds, fs in sorted(os.walk(top)):
        for f in sorted(fs):
            p = f"{d}/{f}"; print(p, oct(os.lstat(p).st_mode), repr(os.readlink(p)) if os.path.islink(p) else repr(open(p).read()))
