#!/bin/bash
# Inside the container, with a network: binary packages from Gentoo's own binhost.
#   ALM_NET=1 container/run.sh -w WORKDIR bash /src/container/binhost.sh [PROGRAM]
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
alm=${1:-/src/build/alm} U=https://distfiles.gentoo.org/releases/amd64/binpackages/23.0/x86-64
export NO_COLOR=1 FEATURES=-news PKGDIR=/var/tmp/pk; bad=0; cd /work
ok() { if eval "$2"; then echo "good: $1"; else echo "BAD:  $1"; bad=1; fi; }
rm -r /etc/portage/binrepos.conf; mkdir /etc/portage/binrepos.conf
printf '[gentoo]\npriority = 1\nsync-uri = %s\nverify-signature = true\n' $U > /etc/portage/binrepos.conf/gentoo.conf

rm -rf /etc/portage/gnupg; $alm -p -g app-text/tree > o0 2>&1; ok "looking at a plan makes no keys" '[[ ! -e /etc/portage/gnupg ]]'
$alm -g app-text/tree app-misc/figlet > o1 2>&1; ok "installs without keys, which are made first" '[[ $? == 0 && -s /etc/portage/gnupg/pubring.kbx ]] && tree --version && figlet ok > /dev/null'
ok "the signature was checked" 'grep -q "Good signature from \"Gentoo" o1'
mv /etc/portage/gnupg /var/tmp/gn; mkdir -m 700 /etc/portage/gnupg; $alm -1 -g app-text/tree > o2 2>&1; ok "a key it does not know is refused" '[[ $? != 0 ]] && grep -q "is not valid, or its key is not trusted" o2'
rm -r /etc/portage/gnupg; mv /var/tmp/gn /etc/portage/gnupg

names() { grep -E '^\[(ebuild|binary)' $1 | sed -E 's/^\[([a-z]+)[^]]*\] ([^ ]+).*/\1 \2/; s/::[a-z-]+//; s/:[^ ]*//' | if [[ $2 ]]; then sed -E '/^binary/s/-[0-9]+$//'; else cat; fi | sort; }
while read -r a; do # versions a binary needs beyond its ebuild, and builds that differ in their flags
	emerge -p --color=n $a > e 2>&1; x=$?; $alm -p $a > r 2>&1; y=$?; ok "the plan of emerge: $a ($(names r | wc -l))" '[[ $x == $y && $(names e x) == "$(names r)" && $(names r) ]]'
done <<L
-g dev-libs/crc32c
-g dev-libs/snowball-stemmer sci-libs/colamd
-G app-misc/tmux
L
exit $bad
