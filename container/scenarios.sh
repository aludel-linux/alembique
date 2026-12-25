#!/bin/bash
# Inside the container: the same story, told once with emerge and once with this program.
#   scenarios.sh emerge|alm OUT [PART]...      then tests compare the two OUT files (diff)
# After every step it writes the exit status and the whole visible state: installed packages, their files,
# proposals for configuration files, the world file, and what the ebuilds themselves saw in every phase.
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
who=$1 out=$2; shift 2; parts=" ${*:-phases conf blocks libs deps fail kinds used rest} "
part() { [[ $parts == *" $1 "* ]]; }
export CLEAN_DELAY=0 EMERGE_WARNING_DELAY=0 COLLISION_IGNORE= NOCOLOR=1
if [[ $who == alm ]]; then cp "$([[ -x /work/alm ]] && echo /work/alm || echo /src/build/alm)" /tmp/alm; m=(/tmp/alm) quick=(/tmp/alm --quickpkg); ebuild=(/tmp/alm ebuild)
else m=(emerge --quiet-build=y --quiet) quick=(quickpkg --include-config=y) ebuild=(ebuild); fi
ov=/var/tmp/lab; L=/var/tmp/lab-log
mkdir -p $ov/{profiles/updates,metadata,eclass,lab} /etc/portage/{repos.conf,sets,env,package.use}
echo lab > $ov/profiles/repo_name; echo lab > $ov/profiles/categories
printf 'masters = gentoo\nthin-manifests = true\nsign-manifests = false\n' > $ov/metadata/layout.conf
printf '[lab]\nlocation = %s\npriority = 90\n' $ov > /etc/portage/repos.conf/lab.conf
cat >> /etc/portage/make.conf <<CONF
CONFIG_PROTECT="/etc /opt/lab/protected"
CONFIG_PROTECT_MASK="/etc/lab/masked"
PKGDIR=/var/tmp/lab-pkg
FEATURES="\${FEATURES} -parallel-fetch"
PORTAGE_ELOG_SYSTEM="save_summary"
CONF
cat > $ov/eclass/labtest.eclass <<'EC'
lab_say() { echo "$*" >> /var/tmp/lab-log; }
lab_vars() {
	local v
	for v in P PN PV PR PVR PF A CATEGORY FILESDIR WORKDIR S DISTDIR T TMPDIR HOME EPREFIX D ED ROOT EROOT SYSROOT ESYSROOT BROOT \
		EBUILD_PHASE EBUILD_PHASE_FUNC MERGE_TYPE REPLACING_VERSIONS REPLACED_BY_VERSION EAPI SLOT USE INHERITED CHOST CBUILD CFLAGS LAB_ENV LC_ALL LANG; do
		if [[ -v ${v} ]]; then printf '    %s=%s [%s]\n' ${v} "${!v}" "$(declare -p ${v} | cut -d' ' -f2)"; else echo "    ${v} unset"; fi
	done
	echo "    uid $(id -u) gid $(id -g) umask $(umask) pwd ${PWD} shopt $(shopt | grep on$ | tr -d '\t' | tr '\n' ' ') set $-"
	echo "    interfaces $(ls /sys/class/net 2>/dev/null | wc -l) $(wc -l < /proc/net/dev)"
}
EXPORT_FUNCTIONS pkg_setup
labtest_pkg_setup() { lab_say "eclass setup ${PF}"; }
EC
eb() { # eb NAME-VERSION, body on stdin
	local pn=${1%-*}; pn=${pn%-[0-9]*}; mkdir -p $ov/lab/$pn/files
	{ printf 'EAPI=%s\nDESCRIPTION="for tests"\nHOMEPAGE="https://example.org/"\nLICENSE="MIT"\nSLOT="0"\nKEYWORDS="amd64 ~amd64"\nS="${WORKDIR}"\n' "${EAPI_:-8}"; cat; } > $ov/lab/$pn/$1.ebuild
}
log_phases='
inherit labtest
IUSE="+on off"
for __p in pretend setup preinst postinst prerm postrm config; do eval "pkg_${__p}() { { echo \"  ${__p} \${PF}\"; lab_vars; } >> /var/tmp/lab-log; }"; done
for __p in unpack prepare configure compile test install; do eval "src_${__p}() { { echo \"  ${__p} \${PF}\"; lab_vars; } >> \"\${T}/src-log\"; [[ ${__p} == prepare ]] && default; [[ ${__p} == install ]] && { insinto /opt/lab; newins \"\${T}/src-log\" phases-\${PV}; }; true; }"; done
unset __p
'
eb phases-1 <<< "$log_phases"; eb phases-2 <<< "$log_phases"; EAPI_=7 eb phases7-1 <<< "$log_phases"
eb conf-1 <<'X'
src_install() { insinto /etc/lab; echo one > a.conf; echo keep > same.conf; echo m1 > m; doins a.conf same.conf; insinto /etc/lab/masked; doins m; echo old > gone.conf; insinto /etc/lab; doins gone.conf; insinto /opt/lab/protected; doins a.conf; }
X
eb conf-2 <<'X'
src_install() { insinto /etc/lab; echo two > a.conf; echo keep > same.conf; echo m2 > m; doins a.conf same.conf; insinto /etc/lab/masked; doins m; insinto /opt/lab/protected; doins a.conf; }
X
eb conf-3 <<'X'
src_install() { insinto /etc/lab; echo three > a.conf; echo keep > same.conf; doins a.conf same.conf; }
X
for v in 1 2; do eb labfoo-$v <<X
SLOT="0/$v"
src_compile() { echo 'int foo(){return $v;}' > f.c; gcc -O2 -shared -fPIC -Wl,-soname,liblabfoo.so.$v -o liblabfoo.so.$v f.c || die; }
src_install() { dolib.so liblabfoo.so.$v; dosym liblabfoo.so.$v /usr/\$(get_libdir)/liblabfoo.so; }
X
done
eb labapp-1 <<'X'
RDEPEND="lab/labfoo:="
DEPEND="${RDEPEND}"
src_compile() { echo 'int foo();int main(){return foo();}' > m.c; gcc -O2 -o labapp m.c -llabfoo || die; gcc -c -o labstart.o -x c - <<< 'int start;' || die; }
src_install() { dobin labapp; insinto /usr/$(get_libdir); doins labstart.o; }
X
eb old-1 <<'X'
src_install() { insinto /opt/lab; echo old > shared; doins shared; echo o > only-old; doins only-old; }
X
eb new-1 <<'X'
RDEPEND="!lab/old"
src_install() { insinto /opt/lab; echo new > shared; doins shared; }
X
eb hard-1 <<'X'
RDEPEND="!!lab/new"
src_install() { insinto /opt/lab; echo hard > shared; doins shared; }
X
eb linkdir-1 <<'X'
src_install() { dodir /opt/lab/thing; echo t > "${ED}"/opt/lab/thing/t; }
X
eb linkdir-2 <<'X'
src_install() { dosym nowhere /opt/lab/thing; }
X
eb newline-1 <<'X'
src_install() { insinto /opt/lab; echo n > $'new\nline'; doins $'new\nline'; }
X
eb collide-1 <<'X'
src_install() { insinto /opt/lab; echo c > shared; doins shared; }
X
eb leaf-1 <<'X'
src_install() { keepdir /opt/lab/leaf; }
X
eb leaf-2 <<'X'
src_install() { keepdir /opt/lab/leaf; dodir /opt/lab/empty; }
X
eb tool-1 <<'X'
src_install() { exeinto /opt/lab/bin; printf '#!/bin/sh\necho tool\n' > tool; doexe tool; }
X
eb mid-1 <<'X'
RDEPEND="lab/leaf"
PDEPEND="lab/post"
X
eb post-1 <<'X'
RDEPEND="lab/mid"
X
eb top-1 <<'X'
IUSE="extra"
RDEPEND="lab/mid extra? ( lab/extra )"
BDEPEND="lab/tool"
src_compile() { [[ $(/opt/lab/bin/tool) == tool ]] || die "no tool"; }
src_install() { insinto /opt/lab; echo top > top; doins top; use extra && { echo e > extra-was-on; doins extra-was-on; }; :; }
X
eb extra-1 <<< ''
for s in 1 2 3; do eb multi-$s <<X
SLOT="$s"
src_install() { insinto /opt/lab/multi; echo $s > s$s; doins s$s; }
X
done
eb bad-1 <<'X'
src_compile() { false || die "on purpose"; }
X
eb needsbad-1 <<'X'
RDEPEND="lab/bad"
X
eb badpost-1 <<'X'
src_install() { insinto /opt/lab; echo b > badpost; doins badpost; }
pkg_postinst() { die "postinst on purpose"; }
X
eb badpre-1 <<'X'
src_install() { insinto /opt/lab; echo b > badpre; doins badpre; }
pkg_preinst() { die "preinst on purpose"; }
X
eb kinds-1 <<'X'
src_install() {
	insinto /opt/lab/kinds; echo a > 'with space'; doins 'with space'; echo h > h1; doins h1; ln "${ED}"/opt/lab/kinds/h1 "${ED}"/opt/lab/kinds/h2 || die
	mkfifo "${ED}"/opt/lab/kinds/fifo || die; dosym 'with space' /opt/lab/kinds/link; dosym -r /opt/lab/top /opt/lab/kinds/rel
	echo s > s; doins s; fperms 4711 /opt/lab/kinds/s; fowners portage:portage /opt/lab/kinds/s
	dosym nowhere /opt/lab/kinds/dangling; dodir /opt/lab/kinds/d; echo x > "${ED}"/opt/lab/kinds/d/x; echo "ąę" > 'ż ó'; doins 'ż ó'
	echo f > becomes-dir; doins becomes-dir; dodir /opt/lab/kinds/becomes-link; echo y > "${ED}"/opt/lab/kinds/becomes-link/y
	diropts -m0700 -o portage; keepdir /opt/lab/kinds/private/deep; touch -d 2001-02-03 t; insopts -p -m0600; doins t
}
X
eb kinds-2 <<'X'
src_install() {
	insinto /opt/lab/kinds; echo a2 > 'with space'; doins 'with space'; dosym d2 /opt/lab/kinds/d; dodir /opt/lab/kinds/d2; echo x2 > "${ED}"/opt/lab/kinds/d2/x
	dodir /opt/lab/kinds/becomes-dir; echo z > "${ED}"/opt/lab/kinds/becomes-dir/z; echo l > link; doins link
	dosym d2 /opt/lab/kinds/becomes-link
}
X
eb used-1 <<'X'
IUSE="a b +c"
REQUIRED_USE="a? ( !b )"
src_install() { insinto /opt/lab; echo "$(usev a) $(usex b yes no) $(use_enable c) ${LAB_ENV}" > used; doins used; }
pkg_config() { echo configured >> /opt/lab/configured; }
X
eb fetchme-1 <<'X'
SRC_URI="mirror://nowhere/labsrc-1.tar.xz https://example.invalid/x -> labsrc-extra.txt"
S="${WORKDIR}/labsrc-1"
PATCHES=( "${FILESDIR}/p.patch" )
src_install() { insinto /opt/lab; doins data; newins "${DISTDIR}/labsrc-extra.txt" extra; dodoc README; einstalldocs; }
X
eb fetchbad-1 <<'X'
SRC_URI="https://example.invalid/labbad.txt"
src_unpack() { :; }
X
eb nofetch-1 <<'X'
SRC_URI="labmanual.txt"
RESTRICT="fetch"
pkg_nofetch() { echo "nofetch A=${A} DISTDIR=${DISTDIR}" >> /var/tmp/lab-log; }
X
eb envkeep-1 <<'X'
inherit labtest
LAB_GLOBAL="from the first build"
declare -A LAB_MAP=( [x y]="1 2" [z]=$'line\nbreak' )
LAB_ARR=( "a b" c )
src_compile() { LAB_LATE="set in compile"; export LAB_EXP=exported; local LAB_LOCAL=no; }
pkg_prerm() { lab_say "prerm ${LAB_GLOBAL}|${LAB_LATE}|${LAB_EXP}|${LAB_MAP[x y]}|${LAB_MAP[z]}|${LAB_ARR[0]}|${LAB_LOCAL-unset}|$(declare -p LAB_EXP)"; }
X
eb asks-1 <<'X'
IUSE="+a b +mine"
pkg_setup() {
	local f x q
	for f in a b c nosuch mine amd64; do for x in '' '(+)' '(-)'; do for q in "$f$x" "-$f$x" "$f$x?" "!$f$x?" "$f$x=" "!$f$x="; do
		has_version "lab/used[$q]" && echo "yes $q" >> /var/tmp/lab-log || echo "no $q" >> /var/tmp/lab-log
	done; done; done
}
X
eb moved-1 <<'X'
src_configure() { echo early > early; dodoc early; } # as glib does; it does not stay
src_install() { insinto /opt/lab; echo m > moved; doins moved; }
X
eb wantsmoved-1 <<'X'
RDEPEND="lab/moved"
X
mkdir -p /tmp/a/labsrc-1; cd /tmp/a; echo data > labsrc-1/data; echo read > labsrc-1/README; tar cJf /var/cache/distfiles/labsrc-1.tar.xz --mtime=2020-01-01 labsrc-1
echo extra > /var/cache/distfiles/labsrc-extra.txt; echo wrong > /var/cache/distfiles/labbad.txt
printf -- '--- a/data\n+++ b/data\n@@ -1 +1 @@\n-data\n+patched data\n' > $ov/lab/fetchme/files/p.patch
man() { local f=$1 s; shift; s=$(stat -c %s "$f"); echo "DIST ${f##*/} $s BLAKE2B $(b2sum < "$f" | cut -d' ' -f1) SHA512 $(sha512sum < "$f" | cut -d' ' -f1)"; }
{ man /var/cache/distfiles/labsrc-1.tar.xz; man /var/cache/distfiles/labsrc-extra.txt; } > $ov/lab/fetchme/Manifest
echo right > /tmp/a/labbad.txt; man /tmp/a/labbad.txt > $ov/lab/fetchbad/Manifest
echo manual > /tmp/a/labmanual.txt; man /tmp/a/labmanual.txt > $ov/lab/nofetch/Manifest
printf 'lab/multi:1\nlab/extra\n' > /etc/portage/sets/labset
echo 'LAB_ENV="from env file"' > /etc/portage/env/labenv; if [[ -d /etc/portage/package.env ]]; then echo 'lab/used labenv' > /etc/portage/package.env/lab; else echo 'lab/used labenv' >> /etc/portage/package.env; fi
: > $out; : > $L; chmod 666 $L
grep -v '^lab/' /var/lib/portage/world > /tmp/world.base
step() { # step NAME COMMAND...
	local n=$1 r; shift
	"$@" < /dev/null > /tmp/step.log 2>&1; r=$?
	{ echo; echo "=== $n"; echo "status $((r != 0))"
	  echo "installed: $(cd /var/db/pkg; ls -d lab/* lab2/* 2>/dev/null | grep -v MERGING | tr '\n' ' ')"
	  echo "world: $(comm -13 /tmp/world.base /var/lib/portage/world | tr '\n' ' ') sets: $(cat /var/lib/portage/world_sets 2>/dev/null | tr '\n' ' ')"
	  find /opt/lab /etc/lab /usr/lib64/liblabfoo* /usr/bin/labapp /usr/share/doc/{fetchme,kinds}-* -printf '%y %#m %u:%g %n %p -> %l\n' 2>/dev/null | sort -k5
	  while IFS= read -rd '' f; do echo "content $f: $(tr '\n' '~' < "$f")"; done < <(find /opt/lab /etc/lab -type f ! -name '.keep*' ! -name 'phases-*' -print0 2>/dev/null | sort -z)
	  for d in /var/db/pkg/lab/*; do [[ -f $d/CONTENTS ]] && { echo "contents ${d##*/}:"; sed -E 's/ [0-9]{9,}$//; /labapp|liblabfoo/s/ [0-9a-f]{32}$//' $d/CONTENTS | sort; for x in USE IUSE SLOT RDEPEND DEPEND PDEPEND BDEPEND KEYWORDS repository DEFINED_PHASES INHERITED EAPI NEEDED REQUIRES PROVIDES PROPERTIES RESTRICT; do [[ -f $d/$x ]] && echo "  $x: $(cat $d/$x)"; done; }; done
	  [[ -s $L ]] && { echo log:; cat $L; : > $L; }; } >> $out 2>&1
	{ echo "##### $n (exit $r)"; cat /tmp/step.log; } >> $out.log
}
if part phases; then
step phases-new "${m[@]}" -1 =lab/phases-1; for f in /opt/lab/phases-*; do { echo "src log $f"; cat $f; } >> $out; done
step phases-update "${m[@]}" -1u lab/phases
step phases-again "${m[@]}" -1 =lab/phases-2
step phases-down "${m[@]}" -1 =lab/phases-1
step phases-config "${m[@]}" --config lab/phases
step phases-remove "${m[@]}" -C lab/phases
step phases7 "${m[@]}" -1 lab/phases7; for f in /opt/lab/phases-1; do { echo "src log $f"; cat $f; } >> $out; done
step phases7-binary-made "${quick[@]}" =lab/phases7-1
step phases7-binary "${m[@]}" -1K lab/phases7
step phases7-remove "${m[@]}" -C lab/phases7
fi
if part conf; then
step conf-1 "${m[@]}" =lab/conf-1
echo mine > /etc/lab/a.conf; echo mine > /etc/lab/masked/m; echo mine > /opt/lab/protected/a.conf; echo mine > /etc/lab/gone.conf
step conf-2 "${m[@]}" -1 =lab/conf-2
step conf-2-again "${m[@]}" -1 =lab/conf-2
rm -f /etc/lab/._cfg*
step conf-2-remembered "${m[@]}" -1 =lab/conf-2
step conf-3 "${m[@]}" -1 =lab/conf-3
rm /etc/lab/same.conf
step conf-3-deleted "${m[@]}" -1 =lab/conf-3
step conf-remove "${m[@]}" -C lab/conf
fi
if part blocks; then
step b-old "${m[@]}" -1 lab/old
step b-new-over-old "${m[@]}" -1 lab/new
step b-hard "${m[@]}" -1 lab/hard
step b-old-again "${m[@]}" -1 lab/old
step b-remove "${m[@]}" -C lab/hard lab/old
step linkdir-1 "${m[@]}" -1 =lab/linkdir-1
step linkdir-2 "${m[@]}" -1 =lab/linkdir-2
step newline "${m[@]}" -1 lab/newline
step linkdir-remove "${m[@]}" -C lab/linkdir
fi
if part libs; then
step libs-1 "${m[@]}" -1 =lab/labfoo-1 lab/labapp
step libs-2 "${m[@]}" -1O =lab/labfoo-2
step libs-app "${m[@]}" -1 lab/labapp
step libs-remove "${m[@]}" -C lab/labapp lab/labfoo
step old "${m[@]}" lab/old
step new-over-old "${m[@]}" -1 lab/new
step hard-blocked "${m[@]}" -1 lab/hard
step collision "${m[@]}" -1 lab/collide
step new-remove "${m[@]}" -C lab/new
fi
if part deps; then
step top "${m[@]}" lab/top
step depclean-needed "${m[@]}" -c lab/leaf
echo 'lab/top extra' > /etc/portage/package.use/lab
step newuse "${m[@]}" -uDN lab/top
step deep "${m[@]}" -uD lab/top
step depclean-tool "${m[@]}" -c --with-bdeps=n lab/tool
step deselect "${m[@]}" --deselect lab/top
step noreplace "${m[@]}" -n lab/top
step depclean-top "${m[@]}" -c lab/top
step depclean-chain "${m[@]}" -c lab/mid lab/leaf lab/post lab/extra lab/tool
step multi "${m[@]}" lab/multi:1 lab/multi:2 lab/multi:3
step prune "${m[@]}" -P lab/multi
step multi-remove "${m[@]}" -C lab/multi
step set "${m[@]}" @labset
step set-deselect "${m[@]}" --deselect @labset
step set-remove "${m[@]}" -C lab/multi lab/extra
fi
if part fail; then
step fail "${m[@]}" lab/needsbad lab/leaf
step fail-keep-going "${m[@]}" --keep-going lab/needsbad lab/leaf
step fail-postinst "${m[@]}" -1 lab/badpost
step fail-preinst "${m[@]}" -1 lab/badpre
step fail-remove "${m[@]}" -C lab/badpost lab/leaf
fi
if part kinds; then
step kinds-1 "${m[@]}" -1 =lab/kinds-1
echo changed > '/opt/lab/kinds/with space'; echo extra > /opt/lab/kinds/d/mine
step kinds-2 "${m[@]}" -1 =lab/kinds-2
step kinds-remove "${m[@]}" -C lab/kinds; rm -rf /opt/lab/kinds
fi
if part used; then
step used "${m[@]}" -1 lab/used
echo 'lab/used a b' > /etc/portage/package.use/lab
step used-required "${m[@]}" -1 lab/used
echo 'lab/used a -c' > /etc/portage/package.use/lab
step used-changed "${m[@]}" -1U lab/used
step used-asks "${m[@]}" -1 lab/asks
step used-config "${m[@]}" --config lab/used
step used-buildpkg "${m[@]}" -1b lab/used
step used-remove "${m[@]}" -C lab/used
step used-binary "${m[@]}" -1K lab/used
echo 'lab/used b' > /etc/portage/package.use/lab
step used-binary-other-use "${m[@]}" -1k lab/used
step used-only-binary-other-use "${m[@]}" -1K lab/used
step used-buildpkgonly "${m[@]}" -B lab/used
fi
if part rest; then
step fetchme "${m[@]}" -1 lab/fetchme
step fetchbad "${m[@]}" -1 lab/fetchbad
step nofetch "${m[@]}" -1 lab/nofetch
step envkeep "${m[@]}" -1 lab/envkeep
sed -i 's/from the first build/from somewhere else/' $ov/lab/envkeep/envkeep-1.ebuild
step envkeep-remove "${m[@]}" -C lab/envkeep
step moved "${m[@]}" lab/moved lab/wantsmoved
mkdir -p $ov/lab/moved2; mv $ov/lab/moved/moved-1.ebuild $ov/lab/moved2/moved2-1.ebuild; rm -r $ov/lab/moved; echo 'move lab/moved lab/moved2' > $ov/profiles/updates/4Q-2026
if [[ $who == alm ]]; then step fixpackages "${m[@]}" --fixpackages; else step fixpackages fixpackages; fi
step moved-update "${m[@]}" -uDN lab/wantsmoved
step moved-remove "${m[@]}" -C lab/moved2 lab/wantsmoved
step ebuild-phases "${ebuild[@]}" $ov/lab/leaf/leaf-1.ebuild clean install qmerge
step ebuild-unmerge "${ebuild[@]}" $ov/lab/leaf/leaf-1.ebuild unmerge
fi
{ echo; echo "=== left over"; find /opt/lab /etc/lab /var/tmp/lab-pkg -type f 2>/dev/null | sort; ls /work/tmp/portage/*; cat /var/lib/portage/preserved_libs_registry 2>/dev/null; } >> $out
