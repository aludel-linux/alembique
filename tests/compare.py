#!/usr/bin/env python3
"""Compares plans with the real emerge -p of a Gentoo root, without writing to it.

compare.py ROOT [-- emerge arguments]     one comparison
compare.py ROOT --each FILE               one comparison per line of FILE, eight at a time

With RESOLVER_P_CACHE=DIR the answers of emerge are kept there and used again. Use a new
directory after the root changes.

emerge runs from the root itself inside bubblewrap: read-only, no network, not as root.
"""
import concurrent.futures as cf, hashlib, json, os, re, shlex, subprocess, sys, time

HERE = os.path.dirname(os.path.abspath(__file__))
MINE = os.path.join(HERE, "..", "build", "alm-look")
LINE = re.compile(r"^\[(?:ebuild|binary)\s[^\]]*\]\s+([^\s:]+)")

def plan(text):
    return {m[1] for l in text.splitlines() if (m := LINE.match(l))}

def run(cmd):
    t = time.monotonic()
    p = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
    return p, time.monotonic() - t

def compare(root, args):
    box = ["bwrap", "--ro-bind", root, "/", "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp", "--tmpfs",
           "/var/tmp", "--tmpfs", "/run", "--tmpfs", "/var/lib/gentoo/news", "--unshare-all", "--die-with-parent", "--clearenv", "--setenv", "PATH",
           "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "--setenv", "HOME", "/tmp"]
    keep = os.environ.get("RESOLVER_P_CACHE")
    path = keep and os.path.join(keep, hashlib.sha1("\0".join([root, *args]).encode()).hexdigest() + ".json")
    if path and os.path.exists(path):
        out, err, code, te = json.load(open(path))
    else:
        e, te = run(box + ["emerge", "--ignore-default-opts", "--pretend", "--color", "n", *args])
        out, err, code = e.stdout, e.stderr, e.returncode
        if path:
            os.makedirs(keep, exist_ok=True)
            json.dump([out, err, code, te], open(path, "w"))
    a = plan(out)
    m, tm = run([MINE, "--system", root, *args])
    b = plan(m.stdout)
    text = [f"{' '.join(args)}: emerge {len(a)} ({te:.1f} s, exit {code}), "
           f"alembique {len(b)} ({tm * 1000:.0f} ms, exit {m.returncode}), {'SAME' if a == b else 'DIFFERENT'}"]
    text += [f"  only emerge:     {x}" for x in sorted(a - b)[:40]]
    text += [f"  only alembique: {x}" for x in sorted(b - a)[:40]]
    if a != b:
        text += ["  emerge says: " + l for l in err.splitlines() if re.search("masked|unsatisf|conflict|REQUIRED|USE|required by", l)][:8]
        text += ["  alembique says: " + l for l in m.stdout[m.stdout.find("Total:"):].splitlines()[2:10]]
    return a == b, "\n".join(text)

root = os.path.abspath(sys.argv[1])
rest = sys.argv[2:]
jobs = [shlex.split(l) for l in open(rest[1]) if l.strip()] if rest[:1] == ["--each"] else [rest[1:] if rest[:1] == ["--"] else rest]
with cf.ThreadPoolExecutor(8) as pool:
    done = list(pool.map(lambda j: compare(root, j), jobs))
print("\n".join(t for _, t in done))
print(f"\n{sum(ok for ok, _ in done)} of {len(done)} plans are the same")
