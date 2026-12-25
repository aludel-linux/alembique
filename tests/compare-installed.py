#!/usr/bin/env python3
"""Compares two snapshots (tests/snapshot.py): what emerge installed and what this program installed.
   compare-installed.py REF.json MINE.json [-v]"""
import json, re, sys

ref, mine = (json.load(open(p)) for p in sys.argv[1:3])
verbose = "-v" in sys.argv
# Different by nature: when, with which settings and in which directory something was built.
SKIP = {"BUILD_TIME", "COUNTER", "environment.bz2", "BUILD_ID", "BINPKGMD5", "metadata", "REPO_REVISIONS"}
ORDERLESS = {"NEEDED", "NEEDED.ELF.2", "USE", "IUSE_EFFECTIVE", "PKGUSE", "FEATURES", "REQUIRES", "PROVIDES", "INHERITED", "DEFINED_PHASES"}
problems = {}
def note(kind, cpv, text): problems.setdefault(kind, []).append((cpv, text))
same_files = other_content = 0
for cpv, r in ref.items():
    if cpv == "@global":
        for f, t in r.items():
            if t != mine[cpv].get(f): note("global " + f, cpv, "")
        continue
    m = mine.get(cpv)
    if not r: continue
    if not m: note("not installed", cpv, ""); continue
    for k in sorted(set(r["meta"]) | set(m["meta"])):
        if k in SKIP: continue
        a, b = r["meta"].get(k), m["meta"].get(k)
        if a is None or b is None: note(f"meta {k} " + ("missing" if b is None else "extra"), cpv, (a or b)[:200]); continue
        if k == "SIZE":
            if abs(int(a) - int(b)) > 0.02 * int(a) + 64: note("meta SIZE", cpv, f"{a.strip()} {b.strip()}")
            continue
        if k in ORDERLESS: a, b = sorted(a.split()), sorted(b.split())
        if a != b: note("meta " + k, cpv, f"\n      ref  {str(a)[:400]}\n      mine {str(b)[:400]}" if isinstance(a, str) else f" -{sorted(set(a) - set(b))[:8]} +{sorted(set(b) - set(a))[:8]}")
    for p in sorted(set(r["contents"]) | set(m["contents"])):
        a, b = r["contents"].get(p), m["contents"].get(p)
        if a is None or b is None: note("path " + ("missing" if b is None else "extra"), cpv, p); continue
        if a[0] != b[0] or (a[0] == "sym" and a[1] != b[1]): note("path kind or link", cpv, f"{p} {a} {b}"); continue
        x, y = r["files"].get(p), m["files"].get(p)
        if not x or not y:
            if bool(x) != bool(y): note("file gone", cpv, p)
            continue
        for k in ("type", "mode", "own", "links", "xattr", "to"):
            if x.get(k) != y.get(k): note("file " + k, cpv, f"{p} {x.get(k)} {y.get(k)}")
        if x.get("sha") == y.get("sha"): same_files += "sha" in x
        else:
            other_content += 1
            note("content " + ("of ELF" if x.get("elf") else "of .a" if p.endswith(".a") else "of other files"), cpv, f"{p} {x['size']} {y['size']}")
for k in sorted(problems):
    v = problems[k]
    print(f"{k}: {len(v)}")
    for cpv, t in v[: 1000 if verbose else 6]: print(f"    {cpv}: {t}")
print(f"\n{sum(1 for k, v in mine.items() if v and k != '@global')} packages, {same_files} files identical, {other_content} with other content")
