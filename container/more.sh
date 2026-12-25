#!/bin/bash
# Inside the container: what the story cannot compare with emerge - several builds at a time, interruptions,
# resuming, two programs at once, package files read by the other program, syncing.
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
cp "$([[ -x /work/alm ]] && echo /work/alm || echo /src/build/alm)" /tmp/alm; r=/tmp/alm
export CLEAN_DELAY=0 NOCOLOR=1 EMERGE_WARNING_DELAY=0
SECONDS=0 PARTS=" ${*:-jobs stop twice files ask sync} "; part() { [[ $PARTS == *" $1 "* ]]; }
ov=/var/tmp/lab L=/var/tmp/lab-log; good=0 bad=0
ok() { if [[ $2 == "$3" ]]; then good=$((good+1)); else bad=$((bad+1)); echo "FAILED $1"; echo "   got  $(head -c 600 <<< "$2")"; echo "   want $(head -c 600 <<< "$3")"; fi; }
mkdir -p $ov/{profiles,metadata,lab} /etc/portage/repos.conf
echo lab > $ov/profiles/repo_name; echo lab > $ov/profiles/categories; printf 'masters = gentoo\nthin-manifests = true\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\npriority = 90\n' $ov > /etc/portage/repos.conf/lab.conf
printf 'PKGDIR=/var/tmp/lab-pkg\nPORTAGE_ELOG_SYSTEM="save_summary"\n' >> /etc/portage/make.conf
eb() { local pn=${1%-*}; mkdir -p $ov/lab/$pn; { printf 'EAPI=8\nDESCRIPTION="for tests"\nHOMEPAGE="https://example.org/"\nLICENSE="MIT"\nSLOT="0"\nKEYWORDS="amd64"\nS="${WORKDIR}"\n'; cat; } > $ov/lab/$pn/$1.ebuild; }
have() { (cd /var/db/pkg; ls -d lab/* 2>/dev/null | tr '\n' ' '); }
note='src_compile() { flock /var/tmp/l true 2>/dev/null; echo "start ${PN} $(date +%s.%N)" >> "${T}/w"; sleep ${NAP:-0.5}; echo "end ${PN} $(date +%s.%N)" >> "${T}/w"; }
src_install() { insinto /opt/lab; newins "${T}/w" ${PN}; }'
all=; for i in {1..12}; do
	d=; for k in 1 2; do j=$((i - 3 * k)); [[ $j -gt 0 ]] && d+=" lab/p$j"; done
	eb p$i-1 <<< "RDEPEND=\"$d\"
BDEPEND=\"$d\"
$note"; all+=" lab/p$i"; done
eb q1-1 <<< "$note"
if part jobs; then
$r -1 --jobs 6 $all > /tmp/o 2>&1; ok "jobs: status" $? 0
ok "jobs: installed" "$(have | wc -w)" 12
ok "jobs: order" "$(python3 - <<'P'
import re
t={}
for i in range(1,13):
    for l in open(f"/opt/lab/p{i}"): k,n,s=l.split(); t[(k,n)]=float(s)
bad=[(i,j) for i in range(1,13) for j in (i-3,i-6) if j>0 and t[("start",f"p{i}")]<t[("end",f"p{j}")]]
ev=sorted([(v,1 if k[0]=="start" else -1) for k,v in t.items()]); m=c=0
for _,d in ev: c+=d; m=max(m,c)
print(bad, "parallel" if m>1 else "one at a time")
P
)" "[] parallel"
ok "counters differ" "$(for c in /var/db/pkg/lab/*/COUNTER; do echo "$(<$c)"; done | sort -u | wc -l)" 12
ok "emerge can read it" "$(emerge -C --quiet lab/p12 >/dev/null 2>&1; have | wc -w)" 11
$r -C $all > /tmp/o 2>&1; ok "removed" "$(have)" ""
ok "no directories left" "$(ls -d /opt/lab /var/db/pkg/lab 2>/dev/null)" ""
fi
if part stop; then
# a failure in the middle, then resume
eb q2-1 <<< 'RDEPEND="lab/q1"
src_compile() { [[ -e /var/tmp/may ]] || die "not yet"; }'; eb q3-1 <<< 'RDEPEND="lab/q2"'; eb q4-1 <<< ''
$r lab/q3 lab/q4 > /tmp/o 2>&1; ok "fails" $? 1; ok "what came before stays" "$(have | grep -c "q1-1.*\(q2\|q3\)")$(have | grep -c q1-1)" 01
$r --resume > /tmp/o 2>&1; ok "resume fails the same way" $? 1
touch /var/tmp/may; $r --resume > /tmp/o 2>&1; ok "resume" $? 0; ok "resumed" "$(have)" "lab/q1-1 lab/q2-1 lab/q3-1 lab/q4-1 "
ok "world after resume" "$(grep ^lab /var/lib/portage/world | tr '\n' ' ')" "lab/q3 lab/q4 "
$r --resume > /tmp/o 2>&1; ok "nothing left to resume" $? 2
$r -C lab/q{1,2,3,4} >/dev/null 2>&1
# stopped by hand
eb slow-1 <<< 'src_compile() { echo $$ > /var/tmp/lab-pid-${PN} 2>/dev/null; sleep 60; }'
$r -1 lab/q1 lab/slow > /tmp/o 2>&1 & p=$!; for i in {1..60}; do grep -q "Compiling source.*slow" /tmp/o && break; sleep .2; done; sleep .5
kill -INT $p; wait $p; ok "interrupted" $? 130; sleep .3; ok "nothing keeps running" "$(pgrep -f 'sleep 60' | wc -l)" 0
ok "the finished one stays" "$(have)" "lab/q1-1 "; $r -C lab/q1 >/dev/null 2>&1
# killed in the middle of installing
eb big-1 <<< 'src_install() { dodir /opt/lab/big; for ((i = 0; i < 4000; i++)); do echo $i > "${ED}/opt/lab/big/$i"; done; }'
$r -1 lab/big > /tmp/o 2>&1 & p=$!; for i in {1..400}; do [[ -e /opt/lab/big ]] && break; sleep .05; done; kill -9 $p; wait $p 2>/dev/null
n=$(ls /opt/lab/big 2>/dev/null | wc -l); [[ $n -lt 4000 ]] || echo "(was too fast to be killed in the middle)"
$r -1 lab/big > /tmp/o 2>&1; ok "installs over the remains" "$? $(have) $(ls /opt/lab/big | wc -l) $(ls -d /var/db/pkg/lab/-MERGING* 2>/dev/null)" "0 lab/big-1  4000 "
$r -C lab/big >/dev/null 2>&1; ok "and leaves nothing" "$(find /opt/lab 2>/dev/null | head -5)" ""
fi
if part twice; then
# two programs at once
for i in 1 2 3 4 5 6; do $r -1 lab/p$i > /tmp/o$i 2>&1 & done; $r -1 lab/p1 > /tmp/o7 2>&1; wait
ok "two at once" "$(have)" "lab/p1-1 lab/p2-1 lab/p3-1 lab/p4-1 lab/p5-1 lab/p6-1 "; $r -C $all >/dev/null 2>&1
fi
if part files; then
# package files, both ways and both formats
for f in gpkg xpak; do
	export BINPKG_FORMAT=$f; eb pk-1 <<< 'src_install() { insinto /opt/lab; echo x > pk; doins pk; fowners portage /opt/lab/pk; fperms 4755 /opt/lab/pk; }
pkg_postinst() { echo "post ${MERGE_TYPE}" > /opt/lab/post; }'
	rm -rf /var/tmp/lab-pkg; $r -1b lab/pk >/tmp/o 2>&1; a=$(sed "s/ [0-9]*$//" /var/db/pkg/lab/pk-1/{CONTENTS,RDEPEND,USE,SLOT} 2>/dev/null | md5sum); $r -C lab/pk >/dev/null 2>&1
	emerge -1K --quiet lab/pk > /tmp/o 2>&1; ok "$f: emerge installs mine" "$? $(cat /opt/lab/post) $(stat -c '%a %U' /opt/lab/pk) $(sed "s/ [0-9]*$//" /var/db/pkg/lab/pk-1/{CONTENTS,RDEPEND,USE,SLOT} 2>/dev/null | md5sum)" "0 post binary 4755 root $a"
	emerge -C --quiet lab/pk >/dev/null 2>&1; rm -rf /var/tmp/lab-pkg; emerge -1B --quiet lab/pk > /tmp/o 2>&1
	$r -1K lab/pk > /tmp/o 2>&1; ok "$f: this installs emerge's" "$? $(cat /opt/lab/post) $(stat -c '%a %U' /opt/lab/pk) $(sed "s/ [0-9]*$//" /var/db/pkg/lab/pk-1/{CONTENTS,RDEPEND,USE,SLOT} 2>/dev/null | md5sum)" "0 post binary 4755 root $a"
	f=$(find /var/tmp/lab-pkg -name 'pk-1*' -type f | head -1); printf X | dd of="$f" bs=1 seek=$(($(stat -c %s "$f") / 2)) conv=notrunc 2>/dev/null
	$r -C lab/pk >/dev/null 2>&1; rm -f /opt/lab/post; $r -1K lab/pk > /tmp/o 2>&1; ok "$BINPKG_FORMAT: a damaged file is refused" "$? $(have)" "1 "
done; unset BINPKG_FORMAT
fi
if part ask; then
# questions
eb p1-2 <<< ''; ok "portageq" "$(for q in "match / lab/p1" "best_visible / lab/p1" "envvar PKGDIR" "get_repos /" "get_repo_path / gentoo" "vdb_path" "envvar CHOST" "distdir" "has_version / sys-libs/glibc" "best_version / sys-libs/glibc" "mass_best_visible / lab/p1 sys-libs/zlib"; do $r portageq $q 2>&1; echo "$?"; done)" \
	"$(for q in "match / lab/p1" "best_visible / lab/p1" "envvar PKGDIR" "get_repos /" "get_repo_path / gentoo" "vdb_path" "envvar CHOST" "distdir" "has_version / sys-libs/glibc" "best_version / sys-libs/glibc" "mass_best_visible / lab/p1 sys-libs/zlib"; do portageq $q 2>/dev/null; echo "$?"; done)"
ok "not root" "$(python3 -c "import os; os.setgroups([]); os.setgid(1000); os.setuid(1000); os.execv('/tmp/alm', ['alm', '-1', 'lab/p1'])" 2>&1 | grep -c 'only root')" 1
ok "the answer no" "$(echo n | $r -1a lab/p1 > /dev/null 2>&1; echo "$? $(have)")" "130 "
ok "unknown option" "$($r --frobnicate lab/p1 >/dev/null 2>&1; echo $?)" 2
ok "no such package" "$($r lab/none >/dev/null 2>&1; echo $((  $? != 0 )))" 1
fi
if part sync; then
# syncing from a git repository
g=/var/tmp/up; git init -q -b main $g; cp -r $ov/. $g/; sed -i s/lab/labgit/ $g/profiles/repo_name; git -C $g add -A; git -C $g -c user.name=t -c user.email=t@example.org commit -qm 1
printf '[labgit]\nlocation = /var/tmp/labgit\nsync-type = git\nsync-uri = file://%s\n' $g > /etc/portage/repos.conf/labgit.conf
$r --sync labgit > /tmp/o 2>&1; [[ -d /var/tmp/labgit ]] || cat /tmp/o; ok "clone" "$? $(cat /var/tmp/labgit/profiles/repo_name)" "0 labgit"
mkdir $g/lab/synced; cp $g/lab/p1/p1-1.ebuild $g/lab/synced/synced-1.ebuild; git -C $g add -A; git -C $g -c user.name=t -c user.email=t@example.org commit -qm 2
$r --sync labgit > /tmp/o 2>&1; ok "pull" "$? $(ls /var/tmp/labgit/lab/synced) $(ls /var/cache/edb/dep/var/tmp/labgit/lab | grep synced)" "0 synced-1.ebuild synced-1"
echo mine >> /var/tmp/labgit/lab/p1/p1-1.ebuild; cp $g/lab/p1/p1-1.ebuild $g/lab/synced/synced-2.ebuild; echo '# changed' >> $g/lab/p1/p1-1.ebuild; git -C $g add -A; git -C $g -c user.name=t -c user.email=t@example.org commit -qm 3
$r --sync labgit > /tmp/o 2>&1; ok "own changes survive" "$? $(tail -1 /var/tmp/labgit/lab/p1/p1-1.ebuild)" "1 mine"
fi
[[ $PARTS != *stop* ]] || ok "the log" "$(qlop -m lab/q1 | grep -c q1)" "$(grep -c '::: completed emerge.*lab/q1-1' /var/log/emerge.log)"
echo "$good good, $bad bad, ${SECONDS} s"
