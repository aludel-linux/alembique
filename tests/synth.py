#!/usr/bin/env python3
"""Writes a made-up Gentoo root of realistic size: synth.py DIR [SEED]."""
import os, random, sys

root = sys.argv[1]
random.seed(int(sys.argv[2]) if len(sys.argv) > 2 else 7)
CATS, PER_CAT, INSTALLED = 160, 115, 1500
flags = [f"f{i}" for i in range(60)]

def put(path, text):
    path = os.path.join(root, path)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)

names = [f"cat-{c}/pkg{c}x{p}" for c in range(CATS) for p in range(PER_CAT)]
random.shuffle(names)
installed = names[:INSTALLED]
put("etc/portage/repos.conf", "[DEFAULT]\nmain-repo = gentoo\n[gentoo]\nlocation = /repo\n")
put("etc/portage/make.conf", 'USE="' + " ".join(flags[:20]) + '"\n')
put("repo/profiles/repo_name", "gentoo\n")
put("repo/profiles/base/make.defaults", 'ARCH="amd64"\nACCEPT_KEYWORDS="amd64"\nACCEPT_LICENSE="*"\n')
os.symlink("../../repo/profiles/base", os.path.join(root, "etc/portage/make.profile"))

for i, cp in enumerate(names):
    # Dependencies point to earlier packages only, and installed ones to installed ones.
    pool = names[max(0, i - 400):i]
    deps = random.sample(pool, min(len(pool), random.randint(3, 14)))
    iuse = random.sample(flags, random.randint(0, 12))
    rdep, vdb = [], []
    for d in deps:
        kind = random.random()
        if kind < 0.3:
            rdep.append(f"{d}:="); vdb.append(f"{d}:0/1=")
        elif kind < 0.5 and iuse:
            f = random.choice(iuse); rdep.append(f"{f}? ( >={d}-1 )"); vdb.append(f"{f}? ( >={d}-1 )")
        elif kind < 0.6:
            alt = random.choice(pool); rdep.append(f"|| ( {d} {alt} )"); vdb.append(f"|| ( {d} {alt} )")
        else:
            rdep.append(f">={d}-1"); vdb.append(f">={d}-1")
    for v, kw, sub in (("1", "amd64", 1), ("1.1", "amd64", 1 if i % 40 else 2), ("2", "~amd64", 3)):
        if v == "1.1" and i % 5:
            kw = "~amd64"
        put(f"repo/metadata/md5-cache/{cp}-{v}",
            f"EAPI=8\nSLOT=0/{sub}\nKEYWORDS={kw}\nIUSE={' '.join(iuse)}\nBDEPEND={' '.join(rdep[:2])}\n"
            f"RDEPEND={' '.join(rdep)}\nLICENSE=GPL-2\nDESCRIPTION=made up\n")
    if i < INSTALLED:
        d = f"var/db/pkg/{cp}-1/"
        for k, t in {"SLOT": "0/1", "EAPI": "8", "repository": "gentoo", "KEYWORDS": "amd64", "RDEPEND": " ".join(vdb),
                     "BDEPEND": " ".join(vdb[:2]), "IUSE": " ".join(iuse),
                     "USE": " ".join(f for f in iuse if f in flags[:20])}.items():
            put(d + k, t + "\n")
put("var/lib/portage/world", "\n".join(installed[-250:]) + "\n")
