#!/bin/bash
# Inside the container: what is installed or removed by hand goes into /etc/alembique/system.conf at once.   wanted.sh PROGRAM
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
export NO_COLOR=1 CLEAN_DELAY=0; S=$1; C=/etc/alembique/system.conf bad=0 n=0
ln -s "$S" /usr/local/bin/alm; mkdir -p /tmp/l; ln -s "$S" /tmp/l/emerge; em=/tmp/l/emerge
echo 'PKGDIR="/tmp/pk"' >> /etc/portage/make.conf
ov=/var/tmp/lab; mkdir -p $ov/{profiles,metadata,sets} $ov/lab/{one,two,dep}; echo lab | tee $ov/profiles/{repo_name,categories} > /dev/null; printf 'masters = gentoo\nthin-manifests = true\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\n' $ov > /etc/portage/repos.conf/lab.conf
for p in one two dep; do printf 'EAPI=8\nDESCRIPTION="t"\nHOMEPAGE="https://example.org"\nLICENSE="MIT"\nSLOT="0"\nKEYWORDS="amd64"\nS="${WORKDIR}"\nIUSE="x"\n' > $ov/lab/$p/$p-1.ebuild; done
echo 'RDEPEND="lab/dep"' >> $ov/lab/one/one-1.ebuild; mkdir -p /etc/portage/sets; echo lab/two > /etc/portage/sets/labset
ok() { local what=$1; shift; ((++n)); "$@" && return; bad=$((bad+1)); echo "bad: $what"; }
has() { grep -qx "$1" $C; }; no() { ! "$@"; }
same() { alm system diff 2>&1 | grep -q '^The settings and the list of wanted packages are as described'; }
quiet() { "$@" < /dev/null > /tmp/log 2>&1; }
alm system init > /dev/null 2>&1; quiet alm system apply -y; ok "the start" same; cp $C /tmp/start
quiet $em lab/one;                 ok "emerge: in the file" has lab/one; ok "emerge: not its dependency" no has lab/dep; ok "emerge: diff" same
grep "^>>> $C" /tmp/log
quiet $em lab/one;                 ok "again: still once" test "$(grep -cx lab/one $C)" = 1
quiet $em -1 lab/two;              ok "-1: not in the file" no has lab/two; ok "-1: diff" same
quiet $em -p lab/two;              ok "-p: not in the file" no has lab/two
quiet $em --noreplace lab/two;     ok "--noreplace" has lab/two; ok "--noreplace: diff" same
quiet $em --deselect lab/two;      ok "--deselect" no has lab/two; ok "--deselect: diff" same
quiet $em @labset;                 ok "a set" has @labset; ok "a set: diff" same
quiet $em --deselect @labset;      ok "a set taken out" no has @labset; ok "a set taken out: diff" same
sed -i '/^lab\/one$/d' $C; quiet $em lab/one; ok "missing only in the file" has lab/one
sed -i 's/^lab\/one$/lab\/one +x   # mine/' $C; quiet alm system apply -y; ok "with a flag" grep -qx x /var/db/pkg/lab/one-1/IUSE; quiet $em lab/one; ok "a flag stays" grep -q '^lab/one +x   # mine$' $C
quiet alm system apply -y; ok "apply leaves it" test -d /var/db/pkg/lab/one-1
quiet $em -C lab/one;              ok "-C" no grep -q '^lab/one' $C; ok "-C: diff" same; ok "-C: its flag is gone, too" no grep -rq lab/one /etc/portage/package.use; grep "^>>> $C" /tmp/log
quiet $em -c;                      ok "--depclean leaves the file" same
echo '[nonsense]' >> $C; quiet $em lab/two; ok "a mistake: installed all the same" test -d /var/db/pkg/lab/two-1; ok "a mistake: said so" grep -q 'was left alone' /tmp/log; ok "a mistake: hands off" no has lab/two
sed -i '$d' $C; quiet $em lab/two; quiet $em -C lab/two
ok "at the end as at the start" diff <(grep -v -e '^$' -e '^\[sets\]$' /tmp/start) <(grep -v -e '^$' -e '^\[sets\]$' $C)
mv $C /tmp/away; quiet $em lab/two; ok "without the file: none is made" no test -e $C; ok "without the file: world" grep -qx lab/two /var/lib/portage/world
echo "$n checks, $bad failed"; exit $((bad > 0))
