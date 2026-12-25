#!/bin/bash
# Inside the container: "alm system" with the settings of the real system.   system.sh PROGRAM story|errors|short|open|mistakes|move|base|binhost
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
cd /work; export NO_COLOR=1 NOCOLOR=1; exec 2>&1
S=$1; T0=$SECONDS; say() { echo; echo "##### $* (+$((SECONDS-T0))s)"; }
state() { for p in app-arch/zip app-editors/nano app-portage/genlop app-misc/jq; do for d in /var/db/pkg/$p-[0-9]*; do [ -d $d ] && echo "  ${d#/var/db/pkg/} $(cat $d/USE | tr ' ' '\n' | grep -E 'ncurses|minimal|natspec|unicode' | tr '\n' ' ') $(cat $d/BUILD_TIME)"; done; done; ls /etc/portage/package.use | grep zz; echo "  world: $(wc -l < /var/lib/portage/world)"; }
want='^\[(ebuild|binary)|^Total|^>>> (Kept|Emerging|Completed|Installing)|^This|^All |still differs|not in the lock|to remove|!!!|^alm:|^Not everything|unmerge'
echo 'PKGDIR="/tmp/pk"' >> /etc/portage/make.conf; mkdir -p /tmp/pk
everything() { (cd /etc/portage; find . -type f | sort | xargs cksum; readlink make.profile; cat /etc/alembique/base.conf 2>&1) | cksum; }
lab() { # a small overlay with one package
	G=/tmp/lab; mkdir -p $G/{profiles,metadata,app-misc/hallo}; echo lab > $G/profiles/repo_name; printf 'masters = gentoo\nthin-manifests = true\n' > $G/metadata/layout.conf
	printf 'EAPI=8\nDESCRIPTION="for tests"\nHOMEPAGE="https://example.org/"\nLICENSE="MIT"\nSLOT="0"\nKEYWORDS="~amd64"\nIUSE="loud"\nS="${WORKDIR}"\nsrc_install() { newbin - hallo <<< "echo flags=${CFLAGS} cc=${CC} $(usev loud) extra=${EXTRA_ONE}"; }\n' > $G/app-misc/hallo/hallo-1.ebuild
}
world() { grep -vE 'omen|gentoo-sources:6|sys-kernel/scx|app-arch/zip' /tmp/w0; }
case $2 in mistakes|move|base|binhost) mkdir -p /etc/alembique; touch /etc/alembique/system.conf ;; *) $S system init | grep -vE "^Your|copy these" ;; esac
cksum /etc/portage/make.conf /etc/portage/package.use/* > /tmp/k; cp /var/lib/portage/world /tmp/w0; cp /etc/alembique/system.conf /tmp/c
# podman gives the container a name of its own; OpenRC's file says the same here, as on a real system
echo "hostname=\"$(cat /etc/hostname)\"" > /etc/conf.d/hostname
levels() { (cd /etc/runlevels; ls -l */* | awk '{ print $9, $10, $11 }'; cat /etc/passwd /etc/group /etc/hostname /etc/conf.d/hostname; readlink /etc/localtime) | cksum; }; levels > /tmp/lv
same() { levels | cmp - /tmp/lv && echo "services and users as before"; cmp /var/lib/portage/world /tmp/w0 && echo "world as before"; cksum /etc/portage/make.conf /etc/portage/package.use/* | grep -v zz-alm | diff - /tmp/k && echo "own settings as before"; }
plans() { grep "^\[" "$1" | sort; }; own() { mkdir -p /tmp/own; for f in use accept_keywords license env mask unmask; do mv /etc/portage/package.$f /tmp/own/; done
	mv /etc/portage/{make.conf,repos.conf,env} /tmp/own/; echo 'CFLAGS="-O2 -pipe"' > /etc/portage/make.conf; ln -sfn ../../var/db/repos/gentoo/profiles/default/linux/amd64/23.0 /etc/portage/make.profile; }
case $2 in
story)
sed -i -e 's/ genlop / /' -e 's/^\[packages\]$/&\napp-editors\/nano +minimal -ncurses/' /etc/alembique/system.conf
say apply; $S system apply -y > s-apply.txt 2>&1; echo "code $?"; grep -E "$want" s-apply.txt; state
say again; $S system apply -y 2>&1 | grep -E "$want"
say history; $S system history
say rollback; sed -i '1i# mine, and only in this file' /etc/alembique/system.conf; $S system apply -y > /dev/null 2>&1; cp /etc/alembique/system.conf /tmp/mine; $S system rollback 1 -y > s-back.txt 2>&1; echo "code $?"; grep -E "$want" s-back.txt; state; same; $S system history
say "and forth"; $S system rollback 2 -y > s-forth.txt 2>&1; echo "code $?"; cmp /etc/alembique/system.conf /tmp/mine && echo "the description as it was written"; grep -E "$want" s-forth.txt; state; say "update, pretended"; $S system apply -p -u 2>&1 | grep ^Total; $S -p -uDN @world | grep ^Total; for f in /usr/bin/genlop /bin/nano; do ls -l $f; done; emerge -p nano 2>&1 | grep nano
;;
errors)
say "bad line"; sed -i 's/^\[packages\]$/&\napp-misc\/jq x264/' /etc/alembique/system.conf; $S system diff; echo "code $?"; cp /tmp/c /etc/alembique/system.conf
say "no such package"; sed -i 's/^\[packages\]$/&\napp-misc\/nonesuch/' /etc/alembique/system.conf; $S system apply -y | tail -6; echo "code $?"; same; cp /tmp/c /etc/alembique/system.conf
say "build that fails"; mkdir -p /etc/portage/patches/app-editors/nano; printf -- '--- a/nope\n+++ b/nope\n@@ -1 +1 @@\n-x\n+y\n' > /etc/portage/patches/app-editors/nano/x.patch
sed -i 's/^\[packages\]$/&\napp-editors\/nano +minimal/' /etc/alembique/system.conf; $S system apply -y > e-fail.txt 2>&1; echo "code $?"; tail -4 e-fail.txt; state; same; rm -r /etc/portage/patches/app-editors/nano
say "answer no"; echo no | $S system apply 2>&1 | tail -3; same
say "other computer, include"; cp /tmp/c /etc/alembique/system.conf; printf 'include more.conf\n[packages @elsewhere]\napp-misc/nonesuch\n[packages @%s]\napp-editors/nano +minimal\n' "$(uname -n)" >> /etc/alembique/system.conf; printf '[use]\n+zstd -test\n' > /etc/alembique/more.conf; $S system diff | grep -E '^  [-+]'; cp /tmp/c /etc/alembique/system.conf
say "plain files"; for n in use accept_keywords; do cat /etc/portage/package.$n/* > /tmp/one; rm -r /etc/portage/package.$n; cp /tmp/one /etc/portage/package.$n; done; cp /etc/portage/package.use /tmp/pu
$S system apply -p | grep -E "$want"; echo "nothing written: $(cmp /etc/portage/package.use /tmp/pu && echo yes)"
say "lock"; $S system lock; head -4 /etc/alembique/system.lock; $S system apply --locked -y 2>&1 | grep -E "$want|repository"
tail -3 /etc/portage/package.use; mkdir /tmp/x; $S -p --deep --newuse @world | grep -E "$want"
;;
short) # the description alone, without the files it was made from, has to give the same plans
	grep -v '^$' /etc/alembique/system.conf | tail -28
	for o in "" -u; do $S -p $o --deep --newuse @world > /tmp/full$o; done; own
	for o in "" -u; do $S system apply -p $o > /tmp/short$o; echo "code $?"; diff <(plans /tmp/full$o) <(plans /tmp/short$o) && echo "same plan: $(plans /tmp/full$o | wc -l)"; done ;;
open) # what alm may choose and what it has to ask for
	own
	t() { say "$1"; sed "$2" /tmp/c > /etc/alembique/system.conf; $S system apply -p $3 > /tmp/t; echo "code $?"; grep -A8 -E "^Chosen|licence|testing|opposite|^alm:|not clear|no package" /tmp/t | grep -vE '^\[|^$|^--' | head -8; grep ^Total /tmp/t; }
	t "testing version" 's/^\[packages\]/&\nneovide/'
	t "opposite" 's/^ffmpeg .*/ffmpeg -opus/' -u
	t "chosen by alm" '/^ffmpeg/d' -u
	t "steam needs 32 bit" 's/^\[packages\]/&\nwine-vanilla +abi_x86_32 -wow64/'
	t "unclear, unknown" 's/^\[packages\]/&\ngit nosuchthing/'
	sed -i 's/ACCEPT_LICENSE="[^"]*"/ACCEPT_LICENSE="-* @FREE"/' /tmp/c # it counts for the rest
	t "licence" 's/^\[packages\]/&\nnet-im\/zoom ~amd64/' ;;
mistakes) # in [system] and [env]: each has to be refused, with nothing written
	s0=$(everything); P='[packages]\nzip\n'
	t() { echo "--- $1"; printf "$2" > /etc/alembique/system.conf; $S system diff 2>&1 | grep -v '^$' | head -${3:-3}; echo "code ${PIPESTATUS[0]}"; [ "$(everything)" = "$s0" ] || echo "SOMETHING WAS WRITTEN"; }
	t "USE in system" "[system]\nUSE=\"a b\"\n$P"
	t "unknown profile" "[system]\nprofile default/linux/amd64/99.0\n$P"
	t "profile of a missing repository" "[system]\nprofile nowhere:x/y\n$P"
	t "local repository that is not there" "[system]\nrepo mine /srv/mine\n$P"
	t "missing env" "[packages]\nzip env:nothing\n"
	t "open quote" "[system]\nCFLAGS=\"-O2\n$P"
	t "bad name" "[system]\n1A=b\n$P"
	t "hash in a value" "[system]\nALM_T=\"a # b\" # said here\n$P" 2
	t "command in a value" "[system]\nALM_T=\"\$(touch /etc/portage/oops)\"\n$P" 2
	t "nothing for this computer" "[system @elsewhere]\nMAKEOPTS=-j2\n$P" 2
	t "without system" "$P" 2 ;;
move) # a computer with another profile, without the overlay and the settings of the description
	mkdir -p /run/o; mount --bind /var/db/repos /run/o; mount -t tmpfs none /var/db/repos; mkdir /var/db/repos/gentoo; mount --bind /run/o/gentoo /var/db/repos/gentoo
	lab
	git -C $G init -q; git -C $G add -A; git -C $G -c user.name=t -c user.email=t@t commit -qm 1
	ln -sfn ../../var/db/repos/gentoo/profiles/default/linux/amd64/23.0/desktop /etc/portage/make.profile; mv /etc/portage/repos.conf /tmp/; s0=$(everything)
	as() { [ "$(everything)" = "$s0" ] && echo "settings as before"; }; count() { ls -d /var/db/pkg/*/*/ | wc -l; }
	d() { { printf '[system]\nprofile default/linux/amd64/23.0/desktop/plasma\nrepo lab file:///tmp/lab\nCFLAGS="-O1 -pipe" MAKEOPTS=-j3\n[env one]\nEXTRA_ONE="a b"\n[packages]\n'; grep -vE 'omen|gentoo-sources:6|sys-kernel/scx' /var/lib/portage/world; echo "hallo $1 env:one"; } > /etc/alembique/system.conf; }
	d "+loud"; say pretend; $S system apply -p; echo "code $?"
	say "no to fetching"; echo no | $S system apply; echo "code $?"; as; ls /var/db/repos
	say "fetched, then something is open"; $S system apply -y 2>&1 | grep -E "^alm:|testing"; as
	d "+loud ~amd64"; say "no to the plan"; echo no | $S system apply | tail -1; as
	n=$($S system apply -p | grep -cE '^\[ebuild'); [ $n = 1 ] || { echo "$n packages to build instead of 1"; exit 1; }
	say apply; $S system apply -y --no-clean > m-apply.txt 2>&1; echo "code $?, $(count) packages"; hallo; readlink /etc/portage/make.profile; tail -4 /etc/portage/make.conf; cat /etc/portage/repos.conf/*; portageq envvar MAKEOPTS
	say again; $S system diff; echo "code $?"
	say back; $S system rollback 1 -y > m-back.txt 2>&1; echo "code $?, $(count) packages"; tail -3 m-back.txt; as; ls /usr/bin/hallo
	say "forth, without the overlay"; rm -r /var/db/repos/lab; $S system rollback 2 -y > m-forth.txt 2>&1; echo "code $?, $(count) packages"; tail -3 m-forth.txt; hallo; ls /var/db/repos ;;
base) # [base]: the file it writes, and that the description may change the base
	lab; s0=$(everything); as() { [ "$(everything)" = "$s0" ] && echo "settings as before"; }; run() { $S "$@" > /tmp/o 2>&1; echo "code $?"; }
	d() { { printf '[system]\nrepo lab /tmp/lab\n[base]\n'; printf "$1"; printf '[packages]\n'; world; printf "$2"; } > /etc/alembique/system.conf; }
	say "a repository nobody knows"; d 'repos gentoo nowhere\n' 'zip\n'; $S system diff; echo "code $?"; as
	say "apply"; d 'repos gentoo lab\nzip\n' 'hallo ~amd64\n'; $S system diff | grep -A4 base.conf; run system apply -y --no-clean; cat /etc/alembique/base.conf; hallo
	say "a port leaves it alone"; USE=-natspec run -p1 app-arch/zip; grep -m2 "base" /tmp/o
	say "again"; $S system diff; echo "code $?"
	say "the description may change it"; d 'repos gentoo lab\nzip\n' 'hallo ~amd64\nzip -crypt\n'; run system apply -y --no-clean; grep -E "$want" /tmp/o; cat /var/db/pkg/app-arch/zip-*/USE
	say "back to the first"; run system rollback 1 -y; grep -E "$want" /tmp/o | tail -3; cat /var/db/pkg/app-arch/zip-*/USE; ls /etc/alembique/base.conf; as
	say "and to the last"; run system rollback 3 -y; grep -E "$want" /tmp/o; tail -3 /tmp/o; cat /etc/alembique/base.conf; cat /var/db/pkg/app-arch/zip-*/USE
	say "empty section"; d '' 'zip -crypt\nhallo ~amd64\n'; $S system diff | sed -n '/base.conf/,/^$/p'; run system apply -y --no-clean; cat /etc/alembique/base.conf
	say "without the section"; sed -i '/^\[base\]$/d' /etc/alembique/system.conf; $S system diff | sed -n '/base.conf/,/^$/p'; run system apply -y --no-clean; ls /etc/alembique/base.conf; $S -p @base 2>&1 | tail -1
	say "a file of the user"; echo 'repos gentoo lab' > /etc/alembique/base.conf; d 'repos gentoo\nzip\n' 'zip -crypt\nhallo ~amd64\n'; $S system diff | sed -n '/base/,/^$/p'; run system apply -y --no-clean; cat /etc/alembique/base.conf
	say "init"; mv /etc/alembique/system.conf /tmp/; printf 'app-arch/zip\napp-misc/hallo\n' > /var/lib/portage/world; $S system init | head -2; sed -n '/^\[base/,/^$/p' /etc/alembique/system.conf ;;
binhost) # [system] with sources of binary packages
	lab; B=/etc/portage/binrepos.conf; s0=$(everything); as() { [ "$(everything)" = "$s0" ] && echo "settings as before"; }; run() { $S "$@" > /tmp/o 2>&1; echo "code $?"; }
	d() { { printf '[system]\nrepo lab /tmp/lab\n'; printf "$1"; printf '[packages]\nzip\n'; world; printf "$2"; } > /etc/alembique/system.conf; }
	same=$(sed -n 's/^sync-uri = //p' $B/*); cat $B/*
	say "as in the file of the user"; d "binhost gentoo $same priority=1 verify-signature=true\n"; $S system diff | grep binhost; echo "said nothing"
	say "not as in that file"; d "binhost gentoo $same priority=1\n"; $S system diff; echo "code $?"; as
	say "another address"; d "binhost gentoo https://example.org/v3 priority=1 verify-signature=true\n"; $S system diff | grep binhost
	say "a package from a binhost"; d 'repo lab /tmp/lab\n' 'hallo ~amd64\n'; run system apply -y --no-clean; cp -r /tmp/pk /tmp/bh; run system rollback 1 -y; rm -r /tmp/pk/app-misc /tmp/pk/Packages; ls /usr/bin/hallo; rm -r /etc/portage/binrepos.conf; s0=$(everything)
	d 'binhost mine file:///tmp/bh priority=3\nFEATURES="${FEATURES} getbinpkg"\n' 'hallo ~amd64\n'; $S system diff | grep -E "binhost|FEATURES"; run system apply -y --no-clean; grep -E "$want" /tmp/o; hallo; cat $B/*
	say "back"; run system rollback 1 -y; as; ls $B/* /usr/bin/hallo; rm -r /tmp/pk/app-misc /tmp/pk/Packages # otherwise the copy kept at home is taken
	say "without a signature where one is asked for"; d 'binhost mine file:///tmp/bh priority=3 verify-signature=true\nFEATURES="${FEATURES} getbinpkg"\n' 'hallo ~amd64\n'; run system apply -y --no-clean; grep -vE "^ *[-+] " /tmp/o | tail -12; ls /usr/bin/hallo; as
	say "nor when its list points elsewhere"; mkdir /tmp/bh2; mv /tmp/bh/app-misc /tmp/bh2/; sed -i 's|^PATH: app-misc.*|&\nBASE_URI: file:///tmp/bh2|' /tmp/bh/Packages; run system apply -y --no-clean; grep -E "signature" /tmp/o | head -2; ls /usr/bin/hallo; as
	say "getbinpkg alone"; d 'FEATURES="${FEATURES} getbinpkg"\n'; $S system diff 2>&1 | grep "no source"
	say "a plain file, and init"; rm -r /etc/portage/binrepos.conf; printf '[one]\nsync-uri = https://example.org/one\nverify-signature = True\npriority = 7\n[v3]\nsync-uri = https://example.org/x86-64-v3\n[secret]\nsync-uri = https://me:word@example.org/\n[long]\nsync-uri = https://example.org/long\nfetchcommand = wget -c\n' > $B
	d 'binhost two https://example.org/two\n'; run system apply -y --no-clean; tail -5 $B; rm /etc/alembique/system.conf; printf 'app-arch/zip\n' > /var/lib/portage/world; $S system init | grep -E "binhost|binrepos"; grep binhost /etc/alembique/system.conf; $S system diff | grep binhost ;;
esac; true
