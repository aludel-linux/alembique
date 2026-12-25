#!/usr/bin/env python3
"""Checks a plan for a synth.py root without sharing code with the resolver: validate.py DIR ARGS..."""
import os, re, subprocess, sys

root, args = sys.argv[1], sys.argv[2:]
exe = os.environ.get("ALM_EXE") or os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "build", "alm-look")
r = subprocess.run([exe, "--system", root, *args], capture_output=True, text=True)
plan = re.findall(r"^\[ebuild[^\]]*\] (\S+?)-([\d.]+):", r.stdout, re.M)
on = {f"f{i}" for i in range(20)}

def meta(path):
    return dict(l.rstrip("\n").split("=", 1) for l in open(path))

state = {}
db = os.path.join(root, "var/db/pkg")
for c in os.listdir(db):
    for pf in os.listdir(f"{db}/{c}"):
        rd = lambda k: open(f"{db}/{c}/{pf}/{k}").read().strip()
        state[f"{c}/{pf[:-2]}"] = ("1", rd("SLOT"), rd("RDEPEND"), "", set(rd("IUSE").split()))
before = set(state)

def leaf_ok(t, st):
    m = re.fullmatch(r"(>=)?(cat-\d+/pkg\d+x\d+)(-1)?(?::(0/\d)?=)?", t)
    assert m, t
    p = st.get(m[2])
    return bool(p) and (not m[4] or m[4] == p[1])

def broken(dep, iuse, st):
    bad = []
    rest = dep
    for f, t in re.findall(r"(f\d+)\? \( (\S+) \)", dep):
        if f in iuse and f in on and not leaf_ok(t, st): bad.append(t)
    rest = re.sub(r"f\d+\? \( \S+ \)", "", rest)
    for a, b in re.findall(r"\|\| \( (\S+) (\S+) \)", rest):
        if not leaf_ok(a, st) and not leaf_ok(b, st): bad.append(f"|| {a} {b}")
    rest = re.sub(r"\|\| \( \S+ \S+ \)", "", rest)
    return bad + [t for t in rest.split() if not leaf_ok(t, st)]

errors = []
for cp, v in plan: # every package must find its dependencies merged already
    m = meta(f"{root}/repo/metadata/md5-cache/{cp}-{v}")
    if "~amd64" == m["KEYWORDS"]: errors.append(f"{cp}-{v} is masked by keywords")
    iuse = set(m["IUSE"].split())
    for t in broken(m["BDEPEND"] + " " + m["RDEPEND"], iuse, state): errors.append(f"{cp}-{v} merged before {t}")
    state[cp] = (v, m["SLOT"], m["RDEPEND"], m["BDEPEND"], iuse)
for cp, (v, slot, dep, _, iuse) in state.items():
    for t in broken(dep, iuse, state): errors.append(f"afterwards {cp}-{v} misses {t}")
# What stays installed passes on what it needs to run: P that uses it must not be built before that is replaced.
def uses(dep, iuse): # without the choices, where it is open which one counts
    dep = re.sub(r"\|\| \( \S+ \S+ \)", "", dep)
    dep = re.sub(r"(f\d+)\? \( (\S+) \)", lambda x: x[2] if x[1] in iuse and x[1] in on else "", dep)
    return {re.sub(r"^>=", "", re.sub(r"(-1)?(:\S*)?$", "", t)) for t in dep.split()}
def reach(starts, through):
    seen, todo = set(), list(starts)
    while todo:
        q = todo.pop()
        if q in seen: continue
        seen.add(q)
        if q in state and through(q): todo += uses(state[q][2] + " " + state[q][3], state[q][4])
    return seen
place, checked = {cp: i for i, (cp, _) in enumerate(plan)}, 0
for cp, i in place.items():
    direct = uses(state[cp][2] + " " + state[cp][3], state[cp][4])
    for q in reach([x for x in direct if x not in place], lambda x: x not in place) & place.keys():
        checked += 1
        if place[q] > i and cp not in reach([q], lambda x: True): errors.append(f"{cp} is built before {q}, which it uses through a package that stays")
print(f"{' '.join(args)}: {len(plan)} packages, {checked} used through others, exit {r.returncode}, {len(errors)} violations")
print("\n".join("  " + e for e in errors[:8]))
sys.exit(bool(errors) or r.returncode != 0 or not plan)
