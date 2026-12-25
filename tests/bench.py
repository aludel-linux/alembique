#!/usr/bin/env python3
"""Portage and alm do the same things in turns: wall time, processor time and peak memory of each.
   container/run.sh -w WORKDIR python3 -I /src/tests/bench.py plan|merge|world|real REPS [PACKAGE...]
Every measurement goes to WORKDIR/PART.json. Printed are medians; when the computer has other work, look at the
best ones in the file instead. The first round, which fills the caches, is not counted for the short commands."""
import json, os, shutil, subprocess, sys, time
part, reps = sys.argv[1], int(sys.argv[2])
os.environ.update(NO_COLOR="1", NOCOLOR="1", CLEAN_DELAY="0", EMERGE_WARNING_DELAY="0", ALM_SNAPSHOTS="no")
shutil.copy("/src/build/alm", "/usr/local/bin/alm")
def run(cmd):
    t = time.monotonic()
    with open("/tmp/out", "w") as o:
        p = subprocess.Popen(cmd, shell=True, executable="/bin/bash", stdout=o, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        _, st, ru = os.wait4(p.pid, 0)
    p.returncode = 0
    return dict(wall=time.monotonic() - t, cpu=ru.ru_utime + ru.ru_stime, rss=ru.ru_maxrss / 1024, code=os.waitstatus_to_exitcode(st))
ov = "/var/tmp/lab"
def eb(name, body):
    d = f"{ov}/lab/{name}"; os.makedirs(d, exist_ok=True)
    open(f"{d}/{name}-1.ebuild", "w").write('EAPI=8\nDESCRIPTION="for tests"\nHOMEPAGE="https://example.org/"\nLICENSE="MIT"\nSLOT="0"\nKEYWORDS="amd64"\nS="${WORKDIR}"\n' + body)
P = {"portage": "emerge", "alm": "alm"}
result = {}
def case(name, make, before=None, check=None, n=reps, warm=True):
    r = {k: [] for k in P}
    for i in range(-1 if warm else 0, n):  # the first round only fills caches
        for k in (list(P) if i % 2 else list(P)[::-1]):
            if before: subprocess.run(before, shell=True, executable="/bin/bash", stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            m = run(make(P[k]))
            bad = m["code"] or (check and subprocess.run(check, shell=True, executable="/bin/bash", stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode)
            if bad: print(f"!!! {name}: {k} failed, {m}\n" + open("/tmp/out").read()[-1500:])
            if i >= 0: m["load"] = os.getloadavg()[0]; m["ok"] = not bad; r[k].append(m)
    result[name] = r
    f = lambda k, w: sorted(x[w] for x in r[k])[len(r[k]) // 2]
    print(f"{name:44} " + "  ".join(f"{k} {f(k,'wall'):7.2f} s wall {f(k,'cpu'):7.2f} s cpu {f(k,'rss'):5.0f} MiB" for k in P), f" x{f('portage','wall')/f('alm','wall'):.0f}", f"load {os.getloadavg()[0]:.0f}", flush=True)
    json.dump(result, open(f"/work/{part}.json", "w"))
if part == "plan":
    case("one package: -p cowsay", lambda p: f"{p} -p games-misc/cowsay")
    case("search by name: -s tmux", lambda p: f"{p} -s tmux")
    case("query: portageq match", lambda p: ("" if p == "emerge" else "alm ") + "portageq match / dev-lang/python")
    case("what can go: -p --depclean", lambda p: f"{p} -p --depclean")
if part == "world":
    case("update: -puDN @world", lambda p: f"{p} -puDN @world", warm=False)
    case("everything again: -pe @world", lambda p: f"{p} -pe @world", warm=False)
if part in ("merge", "real"):
    for d in ("profiles", "metadata"): os.makedirs(f"{ov}/{d}", exist_ok=True)
    os.makedirs("/etc/portage/repos.conf", exist_ok=True)
    open(f"{ov}/profiles/repo_name", "w").write("lab\n"); open(f"{ov}/profiles/categories", "w").write("lab\n")
    open(f"{ov}/metadata/layout.conf", "w").write("masters = gentoo\nthin-manifests = true\n")
    open("/etc/portage/repos.conf/lab.conf", "w").write(f"[lab]\nlocation = {ov}\n")
    open("/etc/portage/make.conf", "a").write('PKGDIR="/var/tmp/lab-pkg"\n')
if part == "merge":
    eb("empty", "src_install() { insinto /opt/lab; newins - empty <<<x; }\n")
    eb("many", 'src_install() { local i; mkdir -p "${ED}/opt/lab/many" || die; for i in {1..5000}; do echo $i > "${ED}/opt/lab/many/$i"; done; }\n')
    for i in range(12): eb(f"p{i}", f"src_install() {{ insinto /opt/lab; newins - p{i} <<<x; }}\n")
    all12 = " ".join(f"lab/p{i}" for i in range(12))
    gone = "rm -rf /var/tmp/lab-pkg; "
    has = lambda n: f"[[ -d /var/db/pkg/lab/{n}-1 ]]"
    case("build and install, 1 tiny package", lambda p: f"{p} -1q lab/empty", check=has("empty"))
    case("12 tiny packages, one at a time", lambda p: f"{p} -1q {all12}", check=has("p11"), n=max(1, reps - 1), warm=False)
    case("12 tiny packages, --jobs 8", lambda p: f"{p} -1q --jobs 8 {all12}", check=has("p11"), n=max(1, reps - 1), warm=False)
    case("install 5000 files", lambda p: f"{p} -1q lab/many", check=has("many"), n=max(1, reps - 1), warm=False)
    case("remove 5000 files", lambda p: f"{p} -Cq lab/many", before="[[ -d /var/db/pkg/lab/many-1 ]] || alm -1q lab/many", check=f"! {has('many')}", n=max(1, reps - 1), warm=False)
    subprocess.run("emerge -1qB lab/many", shell=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    case("5000 files from a binary package: -K", lambda p: f"{p} -1qK lab/many", check=has("many"), n=max(1, reps - 1), warm=False)
if part == "real":
    for x in sys.argv[3:]: case("build " + x, lambda p: f"{p} -1q --nodeps {x}", n=reps, warm=False)
