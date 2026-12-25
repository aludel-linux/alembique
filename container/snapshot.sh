#!/bin/bash
# Inside the container: emerge-webrsync against a pretend mirror, with wrong signatures, wrong checksums and going back.
#   snapshot.sh PROGRAM   (/usr/bin/emerge-webrsync or /tmp/emerge-webrsync, which is a copy of alm); keep the output and compare
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
p=$1; export NOCOLOR=1 GNUPGHOME=/tmp/gh TZ=UTC; mkdir -m700 $GNUPGHOME; mkdir -p /srv/m/snapshots /tmp/r; mv /usr/bin/gemato /usr/bin/gemato.off; cp /src/build/alm /tmp/emerge-webrsync
gpg --batch --quiet --passphrase '' --quick-gen-key 'T <infrastructure@gentoo.org>' ed25519 sign 2>/dev/null; gpg --export -a > /tmp/key.asc
gpg --batch --quiet --passphrase '' --quick-gen-key 'Evil <evil@x.org>' ed25519 sign 2>/dev/null
mk() { # DAYS_AGO KEY [TIME]
	local d=$(date -d "-$1 days" +%Y%m%d) t n; t=${3:-$(( $(date -d $d +%s) + 86400 + 2700 ))}; n=gentoo-$d; rm -rf /tmp/r/$n; mkdir -p /tmp/r/$n/{metadata,profiles,cat/pkg}
	echo "$t x" > /tmp/r/$n/metadata/timestamp.x; echo gentoo > /tmp/r/$n/profiles/repo_name; echo $1 > /tmp/r/$n/cat/pkg/v; touch -d "-$1 days" /tmp/r/$n/cat/pkg/v; echo x > /tmp/r/$n/only-$1
	(cd /tmp/r; tar cJf /srv/m/snapshots/$n.tar.xz $n; cd /srv/m/snapshots; md5sum $n.tar.xz > $n.tar.xz.md5sum; gpg --batch --yes --quiet -u "$2" --output $n.tar.xz.gpgsig --detach-sign $n.tar.xz); }
printf '[gentoo]\nlocation = /work/tree\nsync-type = webrsync\nsync-openpgp-key-path = /tmp/key.asc\n' > /etc/portage/repos.conf/zz.conf
printf 'GENTOO_MIRRORS="http://127.0.0.1:8000"\nDISTDIR=/work/dist\nFEATURES="-news"\n' >> /etc/portage/make.conf
(cd /srv/m; python3 -m http.server --bind 127.0.0.1 8000 2>/work/http) & sleep 1
go() { echo "== $*"; PORTAGE_GPG_KEY=/tmp/key.asc timeout 60 $p "${@:2}" >> /work/log 2>&1; echo "exit $?: $(cd /work/tree && find . -type f | sort | xargs) v$(cat /work/tree/cat/pkg/v) $(stat -c %U /work/tree/cat) keep $(ls /work/dist 2>/dev/null | wc -l) temp $(ls -d /var/tmp/portage/*webrsync* /var/tmp/*webrsync* 2>/dev/null | wc -l)"; }
mkdir -p /work/tree/cat/pkg; echo 9 > /work/tree/cat/pkg/v; mkdir /work/tree/distfiles; echo k > /work/tree/distfiles/own; chown -R portage:portage /work/tree
I=infrastructure@gentoo.org
mk 3 $I; go first; go again; mk 2 $I; go newer
mk 1 evil@x.org; go "wrong key"; mk 1 $I; echo x >> /srv/m/snapshots/gentoo-$(date -d "-1 day" +%Y%m%d).tar.xz; go "wrong sum"
mk 1 $I; : > /srv/m/snapshots/gentoo-$(date -d "-1 day" +%Y%m%d).tar.xz.gpgsig; go "no signature"; go "not asked for" --no-pgp-verify
mk 1 $I; go "kept" -k; go "back" --revert=$(date -d "-3 days" +%Y%m%d); go "back to nothing" --revert=$(date -d "-9 days" +%Y%m%d); mk 5 $I 1000000000; go "lies about its day" --revert=$(date -d "-5 days" +%Y%m%d); go latest
kill %1
