#!/bin/bash
# The whole change-over, in a throw-away copy of a Gentoo: Portage goes, alm takes its place under the old names.
#   ALM_HOST=... container/run.sh -w WORKDIR bash /src/container/replace.sh      about three minutes; "bad" says what went wrong
exec 2>&1; . /etc/profile; export NOCOLOR=1; bad=0
no() { echo "bad: $*"; bad=1; }
mkdir -p /etc/portage/repos.conf
for f in /etc/portage/repos.conf/*; do # repositories in somebody's home are not here
	l=$(sed -n 's/^location *= *//p' "$f" | tail -1); [[ -z $l || -d $l ]] || rm "$f"
done
cp -r /src/distro/overlay /opt/overlay
printf '[alembique]\nlocation = /opt/overlay\npriority = 10\n' > /etc/portage/repos.conf/alembique.conf
d=$(portageq distdir); mkdir -p "$d"
tar -C /src --exclude=./build --exclude=./distro --exclude=./container --exclude=./patches --exclude=./.git -cJf "$d/alembique-0.3.tar.xz" --transform 's,^\.,alembique-0.3,' .
cp /src/build/alm /tmp/alm
/tmp/alm -p --depclean > /work/clean-before.txt
[[ ! -d $(echo /var/db/pkg/app-portage/gentoolkit-*) ]] || /tmp/alm -C app-portage/gentoolkit > /dev/null # needs Portage's Python modules
/tmp/alm -1 sys-apps/alembique app-admin/perl-cleaner virtual/package-manager::alembique > /work/replace.log || no "the change-over itself, see replace.log"
hash -r
[[ ! -e $(echo /var/db/pkg/sys-apps/portage-*) ]] || no "Portage is still there"
for n in emerge ebuild portageq dispatch-conf emerge-webrsync env-update fixpackages quickpkg; do
	[[ $(readlink -f "$(type -P $n)") == /usr/bin/alembique ]] || no "$n is $(type -P $n)"
done
try() { local r; timeout 100 "$@" > /tmp/o; r=$?; echo "\$ $*  (exit $r)"; tail -2 /tmp/o | cut -c1-150; ((r == 0)) || no "$*"; }
try emerge -p -uDN @world
try emerge -p --depclean
try emerge -p @preserved-rebuild
try emerge -s '^neovim$'
try emerge -1 app-editors/nano
try qlist -Iv app-editors/nano
try eselect profile show
try eselect news count
try portageq envvar CFLAGS
try env-update
try emerge -C app-editors/nano
[[ ! -e /usr/bin/nano ]] || no "nano is still there"
((bad)) || echo "all good"; exit $bad
