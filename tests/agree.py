#!/usr/bin/env python3
"""Goes through the answers of emerge kept by compare.py (RESOLVER_P_CACHE) for the commands in FILEs:
   agree.py ROOT FILE...   Which plans do both accept, and are those the same?
   ALM_AT=DIR   that system is a copy now, the answers were taken from ROOT"""
import concurrent.futures as cf, hashlib, json, os, re, shlex, subprocess, sys
here = os.path.dirname(os.path.abspath(__file__))
LINE = re.compile(r"^\[(?:ebuild|binary)\s[^\]]*\]\s+([^\s:]+)", re.M)
root, keep = os.path.abspath(sys.argv[1]), os.environ["RESOLVER_P_CACHE"]
jobs = {}
for f in sys.argv[2:]:
    for l in open(f):
        a = shlex.split(l)
        p = os.path.join(keep, hashlib.sha1("\0".join([root, *a]).encode()).hexdigest() + ".json")
        if a and os.path.exists(p): jobs[l.strip()] = (a, p)
def one(j):
    a, p = j
    try: out, err, code, t = json.load(open(p))
    except ValueError: return None
    m = subprocess.run([here + "/../build/alm-look", "--system", os.environ.get("ALM_AT", root), *a], capture_output=True, text=True)
    return " ".join(a), code, m.returncode, set(LINE.findall(out)), set(LINE.findall(m.stdout)), t, m.stdout
kinds = {}
with cf.ThreadPoolExecutor(10) as pool:
    for r in pool.map(one, jobs.values()):
        if not r: continue
        cmd, ce, cm, e, m, t, text = r
        k = ("both accept, " + ("same" if e == m else "DIFFERENT")) if not ce and not cm else "both refuse" if ce and cm else "only emerge accepts" if not ce else "only this accepts"
        kinds.setdefault(k, []).append((cmd, sorted(e - m), sorted(m - e), text))
for k, v in sorted(kinds.items()):
    print(f"{k}: {len(v)}")
    if k in ("both refuse", "both accept, same"): continue
    for cmd, a, b, text in v[:25]:
        print(f"   {cmd}   only emerge: {' '.join(a[:6])}   only this: {' '.join(b[:6])}")
        if k == "only emerge accepts": print("      " + " | ".join(l.strip() for l in text[text.find("Total:"):].splitlines()[2:6])[:300])
