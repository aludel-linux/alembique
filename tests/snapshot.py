#!/usr/bin/env python3
"""Records what is installed for some packages: metadata, and type/mode/owner/content of every file.
   snapshot.py OUT.json CAT/PF...      (run inside the container)"""
import hashlib, json, os, stat, sys

def entry(path):
    try: st = os.lstat(path)
    except OSError: return None
    e = {"mode": oct(stat.S_IMODE(st.st_mode)), "own": f"{st.st_uid}:{st.st_gid}"}
    if stat.S_ISLNK(st.st_mode): e.update(type="sym", to=os.readlink(path))
    elif stat.S_ISDIR(st.st_mode): e.update(type="dir")
    elif stat.S_ISREG(st.st_mode):
        data = open(path, "rb").read()
        e.update(type="obj", size=st.st_size, sha=hashlib.sha256(data).hexdigest(), elf=data[:4] == b"\x7fELF",
                 links=st.st_nlink)
        e["xattr"] = {n: os.getxattr(path, n).hex() for n in os.listxattr(path) if not n.startswith("user.overlay")}
    else: e.update(type="other")
    return e

def contents(text):
    r = {}
    for l in text.splitlines():
        k, rest = l.split(" ", 1)
        if k == "obj": p, md5, mt = rest.rsplit(" ", 2); r[p] = ["obj", md5]
        elif k == "sym": p, t = rest.split(" -> ", 1); r[p] = ["sym", t.rsplit(" ", 1)[0]]
        else: r[rest] = [k]
    return r

out = {}
for cpv in sys.argv[2:]:
    d = f"/var/db/pkg/{cpv}"
    if not os.path.isdir(d):
        out[cpv] = None
        continue
    files = {}
    for n in sorted(os.listdir(d)):
        if n == "environment.bz2": files[n] = "present"
        else: files[n] = open(f"{d}/{n}", errors="replace").read()
    c = contents(files.pop("CONTENTS", ""))
    out[cpv] = {"meta": files, "contents": c, "files": {p: entry(p) for p in c}}
out["@global"] = {p: (open(p, errors="replace").read() if os.path.isfile(p) else None)
                  for p in ("/etc/ld.so.conf", "/etc/profile.env", "/etc/csh.env", "/var/lib/portage/world")}
json.dump(out, open(sys.argv[1], "w"), indent=1, sort_keys=True)
print("snapshot of", sum(1 for k, v in out.items() if v and k != "@global"), "packages")
