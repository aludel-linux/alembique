#!/bin/bash
# Inside the container: messages by mail, summary mail, command, syslog and file.   elog.sh PROGRAM OUTPUT
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
p=$1 out=$2 ov=/var/tmp/lab; export NOCOLOR=1 CLEAN_DELAY=0 EMERGE_WARNING_DELAY=0
mkdir -p $ov/{profiles,metadata,lab/{loud,other}} /etc/portage/repos.conf /var/tmp/m
echo lab > $ov/profiles/repo_name; echo lab > $ov/profiles/categories; printf 'masters = gentoo\nthin-manifests = true\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\n' $ov > /etc/portage/repos.conf/lab.conf
cat > $ov/lab/loud/loud-1.ebuild <<'X'
EAPI=8
DESCRIPTION="for tests"
HOMEPAGE="https://example.org/"
LICENSE="MIT"
SLOT="0"
KEYWORDS="amd64"
S="${WORKDIR}"
pkg_setup() { elog "from setup"; einfo "an info"; ewarn "a warning"; }
src_compile() { eqawarn "for the packager"; }
src_install() { insinto /usr/share/${PN}; newins - a <<< b; eerror "an error = bad"; ewarn "zażółć gęślą jaźń  "; ewarn "."; ewarn "From here"; ewarn "$(printf 'long %.0s' {1..60})"; }
pkg_postinst() { elog "from postinst"; elog; elog ".two dots"; }
pkg_postrm() { elog "from postrm"; }
X
cp $ov/lab/loud/loud-1.ebuild $ov/lab/other/other-1.ebuild
python3 /src/tests/post.py serve /var/tmp/m/got & sleep 1
printf '#!/bin/bash\n{ echo "args $*" >> /var/tmp/m/sendmail.args; cat > /var/tmp/m/sent.$(ls /var/tmp/m | grep -c sent); }\n' > /var/tmp/sendmail; chmod +x /var/tmp/sendmail
conf=/etc/portage/make.conf; cp $conf /tmp/conf
go() { # NAME LINES -- ARGS
	echo "== $1"; { cat /tmp/conf; echo 'FEATURES="-news"'; echo 'PORTAGE_ELOG_CLASSES="log warn error"'; echo "$2"; } > $conf; shift 2
	"$p" "$@" > /tmp/o 2>&1; echo "exit $?"; tail -40 /tmp/o >> /var/tmp/m/console
}
u() { printf 'PORTAGE_ELOG_MAILURI="%s"\nPORTAGE_ELOG_MAILFROM="%s"\nPORTAGE_ELOG_MAILSUBJECT="%s"\nPORTAGE_ELOG_SYSTEM="%s"\n' "$@"; }
{
S='[x] \${ACTION} \${PACKAGE}'
go mail "$(u "a@test.org 127.0.0.1:2525" "p@test.org" "$S" "mail")" -1 lab/loud lab/other
go remove "$(u "a@test.org 127.0.0.1:2525" "p@test.org" "$S" "mail")" -C lab/other
go login "$(u 'a@test.org user:pa\"s\\\\s@127.0.0.1:2526' "p@test.org" "$S" "mail:qa")" -1 lab/other
go summary "$(u "a@test.org 127.0.0.1:2525" "p@test.org" "$S" "mail_summary:* save_summary:error,log")" -1 lab/loud lab/other
go sendmail "$(u "a@test.org /var/tmp/sendmail" "p@test.org" "$S" "mail-summary")" -1 lab/loud
go custom "$(printf 'PORTAGE_ELOG_SYSTEM="custom:error syslog save:info"\nPORTAGE_ELOG_COMMAND="{ echo \\${PACKAGE}; cat \\${LOGFILE}; } >> /var/tmp/m/custom"\n')" -1 lab/loud
go noserver "$(u "a@test.org 127.0.0.1:2527" "p@test.org" "$S" "mail")" -1 lab/loud
sleep 1; cd /var/tmp/m
for f in got/??; do echo "-- $f"; cat $f.env; done; python3 /src/tests/post.py show got/?? sent.*
echo "-- args"; cat sendmail.args; echo "-- custom"; cat custom; echo "-- syslog"; cat got.syslog
echo "-- logs"; ls /var/log/portage/elog | sed -E 's/[0-9]{8}-[0-9]{6}/TIME/'; sed -E 's/process [0-9]+ on .* for/process N on TIME for/' /var/log/portage/elog/summary.log
cat $(ls /var/log/portage/elog/*loud* | tail -1)
} > $out 2>&1
cp console /work/; pkill -P $$ python3
