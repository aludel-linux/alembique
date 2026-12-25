#!/usr/bin/env python3
"""Compares what container/scenarios.sh recorded for emerge and for this program, step by step.
   compare-story.py REF MINE [-v]"""
import difflib, re, sys
def steps(p):
    phase = ""
    r, name = {}, "start"
    for l in open(p, errors="replace").read().split("\n"):
        # Known and harmless: Portage makes these variables read-only, and names the directory for removals differently.
        l = l.replace("[-rx]", "[-x]").replace("/._unmerge_/lab/", "/lab/").replace(".unmerge/", "/")
        l = re.sub(r"^(obj /opt/lab/phases-\d) .*", r"\1", l)
        if l.startswith("=== "): name = l[4:]
        # S means nothing once a package is installed, and Portage puts its default there.
        if m := re.match(r"  ([a-z]+) \S+-\d$", l): phase = m[1]
        if phase in ("prerm", "postrm", "config") or phase in ("pretend", "setup", "preinst", "postinst"): l = re.sub(r"^    S=\S+", "    S=", l)
        # Unset or empty makes no difference to an ebuild; extdebug only serves Portage's own stack traces.
        l = re.sub(r"^(    [A-Z_]+) unset$", r"\1= [-x]", l)
        l = re.sub(r"extdebug +on ", "", l)
        l = re.sub(r"pwd \S+/empty", "pwd EMPTY", l)
        l = re.sub(r"( set [a-zA-Z]+)$", lambda m: m[1].replace("E", "").replace("T", ""), l)
        r.setdefault(name, []).append(l)
    return r
# Steps that are there to be refused. Any other that fails with both of them compares nothing, and counts as a fault of the story.
REFUSED = set("""b-hard linkdir-2 newline new-over-old hard-blocked collision new-remove depclean-needed fail fail-keep-going
    fail-postinst fail-preinst used-required fetchbad nofetch moved-update""".split())
a, b = steps(sys.argv[1]), steps(sys.argv[2])
full = "-v" in sys.argv
same = 0
for s in (a, b): s.pop("start", None) # what comes before the first step
for n in list(a) + [x for x in b if x not in a]:
    x, y = a.get(n, []), b.get(n, [])
    if x == y: same += 1; continue
    d = [l for l in difflib.unified_diff(x, y, lineterm="", n=0) if not l.startswith(("---", "+++", "@@"))]
    print(f"== {n}: {len(d)} lines differ")
    for l in d[: 10000 if full else 24]: print("  ", l[:330])
broken = [n for n in a if n not in REFUSED and any(re.match(r"status [1-9]", l) for l in a[n])]
if broken: print("fail where they should not, so nothing was compared:", *broken)
print(f"{same} steps the same, {len(set(a) | set(b)) - same} different")
