#!/bin/bash
# Inside the container: installing into a separate ROOT.   root.sh PROGRAM [OUTPUT]
# Run it with emerge and with alm; what it prints and what it leaves should be the same.
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
p=$1 out=${2:-/dev/stdout} R=/var/tmp/other ov=/var/tmp/lab
export CLEAN_DELAY=0 NOCOLOR=1 EMERGE_WARNING_DELAY=0 L=/var/tmp/lab-log; : > $L; chmod 666 $L
mkdir -p $ov/{profiles,metadata,lab} /etc/portage/repos.conf
echo lab > $ov/profiles/repo_name; echo lab > $ov/profiles/categories; printf 'masters = gentoo\nthin-manifests = true\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\npriority = 90\n' $ov > /etc/portage/repos.conf/lab.conf
printf 'PKGDIR=/var/tmp/lab-pkg\nPORTAGE_ELOG_SYSTEM="save_summary"\nEMERGE_DEFAULT_OPTS=""\nFEATURES="-news"\n' >> /etc/portage/make.conf
eb() { local pn=${1%-*}; mkdir -p $ov/lab/$pn; { printf 'EAPI=%s\nDESCRIPTION="for tests"\nHOMEPAGE="https://example.org/"\nLICENSE="MIT"\nSLOT="0/%s"\nKEYWORDS="amd64"\nS="${WORKDIR}"\n' ${2:-8} ${1##*-}; cat; } > $ov/lab/$pn/$1.ebuild; }
say='src_install() { insinto /usr/share/${PN}; newins - ${PV} <<< "${PF}"; insinto /etc/${PN}; newins - conf <<< "${PV}"; echo "A_${PN}=${PV}" > "${T}/90${PN}"; doenvd "${T}/90${PN}"; dosym ../usr/share/${PN} /opt/${PN}; }
note() { echo "${PF} $1 ROOT=${ROOT} EROOT=${EROOT} SYSROOT=${SYSROOT} ESYSROOT=${ESYSROOT} BROOT=${BROOT} old=${REPLACING_VERSIONS} new=${REPLACED_BY_VERSION} $(has_version lab/rt && echo rt) $(has_version lab/tool && echo tool)" >> /var/tmp/lab-log; }
pkg_setup() { note setup; }; pkg_preinst() { note preinst; }; pkg_postinst() { note postinst; [[ -e ${EROOT%/}/usr/share/${PN}/${PV} ]] && echo there >> /var/tmp/lab-log; }; pkg_prerm() { note prerm; }; pkg_postrm() { note postrm; }; pkg_config() { note config; }'
eb tool-1 <<< "$say"; eb lib-1 <<< "$say"; eb rt-1 <<< "$say"; eb post-1 <<< "$say"; eb inst-1 <<< "$say"
eb app-1 <<< "BDEPEND=\"lab/tool\" DEPEND=\"lab/lib:=\" RDEPEND=\"lab/rt:=\" PDEPEND=\"lab/post\" IDEPEND=\"lab/inst\"
$say
src_compile() { echo \"build b:\$(best_version -b lab/tool) d:\$(best_version -d lab/lib) r:\$(best_version -r lab/rt)\" >> /var/tmp/lab-log; }"
eb app-2 7 <<< "BDEPEND=\"lab/tool\" DEPEND=\"lab/lib:=\" RDEPEND=\"lab/rt:= lab/lib:=\"
$say"
eb old-1 6 <<< "DEPEND=\"lab/lib\" RDEPEND=\"lab/rt\"
$say"
step() { # the plan is only compared where both programs print it, and without the order
	echo "== $*"; "$p" "$@" > /tmp/o 2>&1; echo "exit $?"; cp /tmp/o /var/tmp/o-$((n++))
	[[ " $* " == *" -p "* ]] && grep -oE '^\[(ebuild|binary|uninstall)[^]]*\] [^ ]+.*' /tmp/o | sed -E 's/::lab//;s/:0\/[0-9]*//;s/ USE=.*//;s/ +$//' | sort
}
list() { for r in $R ""; do echo "-- ${r:-/}"; (cd ${r:-/} && find opt usr/share etc -newer /tmp/start \( -path '*lab*' -o -path '*app*' -o -name '*tool*' -o -path '*/lib*' -o -path '*rt*' -o -path '*old*' -o -name '90*' -o -name '._cfg*' \) \( -type f -o -type l \) 2>/dev/null | grep -E '(^opt|share|etc|env.d)/(90|env.d/90|\._cfg)?(tool|lib|rt|post|inst|app|old)(/|$)' | sort
	ls -d var/db/pkg/lab/* 2>/dev/null; for x in var/db/pkg/lab/*/; do for k in DEPEND BDEPEND RDEPEND IDEPEND PDEPEND; do [[ -e $x$k ]] && echo "$x$k $(<$x$k)"; done; done; grep -h lab var/lib/portage/world 2>/dev/null; grep -h A_ etc/profile.env 2>/dev/null); done; }
touch /tmp/start; sleep 1; n=0
{
step --root $R -p lab/app; step --root $R lab/app; list
step --root $R -1 lab/old; list
step --root $R -u lab/app; step --root $R -1 =lab/app-1; echo changed > $R/etc/rt/conf; step --root $R -1 lab/rt; list
step --root $R --config lab/rt; step --root $R -C lab/post; step --root $R -k --buildpkg -1 lab/post; step --root $R -1K lab/post; list
step --root $R --depclean lab/old; step --root $R --noreplace lab/rt; step --root $R -p --emptytree lab/app; step --root /var/tmp/third --root-deps -1 lab/app; ROOT=$R step -C lab/rt lab/app
list; echo "-- log"; for i in tool lib rt post inst app old build there; do grep "^$i" $L | sed "s/ *$//"; done
} > $out 2>&1
