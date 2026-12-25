#!/bin/bash
# The ebuild side of alembique. Ebuilds are bash, so this part has to be bash too; everything
# that does not touch the ebuild's own shell lives in the C++ program.
#   ebuild.bash PHASE        PHASE: depend, or the name of a phase function without pkg_/src_
#
# Names starting with __rp_ or __RP_ belong to this file and are never saved with a package.

unset BASH_ENV BASH_COMPAT CDPATH GLOBIGNORE
shopt -s expand_aliases
__rp_phase=$1; shift
__rp_bin=${__RP_DIR}/bin

# ---- EAPI -------------------------------------------------------------------
__rp_eapi() { (( ${EAPI:-0} >= $1 )); }

__rp_shell_options() {
	[[ ${__RP_FORMAT} == exheres ]] && { shopt -s extglob globstar; return; }
	shopt -u patsub_replacement globskipdots 2>/dev/null
	case ${EAPI:-0} in
		[0-5]) BASH_COMPAT=3.2 ;;
		[67]) BASH_COMPAT=4.2 ;;
		8) BASH_COMPAT=5.0 ;;
		*) BASH_COMPAT=5.3; shopt -s patsub_replacement 2>/dev/null ;;
	esac
	export -n BASH_COMPAT
}

# ---- messages ---------------------------------------------------------------
if [[ -t 2 || ${__RP_COLOR} == y ]] && [[ ${NOCOLOR:-no} != @(yes|true) && -z ${NO_COLOR} ]]; then
	__rp_g=$'\e[32;01m' __rp_y=$'\e[33;01m' __rp_r=$'\e[31;01m' __rp_b=$'\e[34;01m' __rp_n=$'\e[0m'
else
	__rp_g= __rp_y= __rp_r= __rp_b= __rp_n=
fi
__rp_say() { # KIND COLOUR MESSAGE
	local kind=$1 colour=$2 line; shift 2
	while IFS= read -r line; do
		printf ' %s*%s %s\n' "${colour}" "${__rp_n}" "${line}" >&2
		[[ ${kind} && $* && -d ${T}/logging ]] && printf '%s %s\n' "${kind}" "${line}" >> "${T}/logging/${EBUILD_PHASE:-other}"
	done < <(echo -e "$*")
	return 0
}
einfo() { __rp_say INFO "${__rp_g}" "$@"; }
einfon() { printf ' %s*%s %b' "${__rp_g}" "${__rp_n}" "$*" >&2; }
elog() { __rp_say LOG "${__rp_g}" "$@"; }
ewarn() { __rp_say WARN "${__rp_y}" "$@"; }
eerror() { __rp_say ERROR "${__rp_r}" "$@"; }
eqawarn() { __rp_say QA "${__rp_y}" "$@"; }
ebegin() { printf ' %s*%s %b ...\n' "${__rp_g}" "${__rp_n}" "$*" >&2; return 0; }
eend() {
	local r=${1:-0}; [[ $# -gt 0 ]] && shift
	if [[ ${r} == 0 ]]; then
		printf ' %s[ ok ]%s\n' "${__rp_g}" "${__rp_n}" >&2
	else
		[[ $* ]] && eerror "$@"
		printf ' %s[ !! ]%s\n' "${__rp_r}" "${__rp_n}" >&2
	fi
	return "${r}"
}
eqatag() { :; }
__vecho() { [[ ${PORTAGE_QUIET} == 1 ]] || echo "$@" >&2; }
debug-print() { :; }
debug-print-function() { :; }
debug-print-section() { :; }

# ---- failure ----------------------------------------------------------------
die() {
	local status=$? quiet= i
	if [[ $1 == -n ]] && __rp_eapi 6; then
		shift
		if [[ ${PORTAGE_NONFATAL} == 1 ]]; then
			[[ $* ]] && eerror "$*"
			return $(( status ? status : 1 ))
		fi
	fi
	set +x
	{
		echo
		echo " ${__rp_r}*${__rp_n} ERROR: ${CATEGORY}/${PF}::${PORTAGE_REPO_NAME} failed (${EBUILD_PHASE:-depend} phase):"
		printf ' %s*%s   %s\n' "${__rp_r}" "${__rp_n}" "${*:-(no error message)}"
		echo " ${__rp_r}*${__rp_n}"
		echo " ${__rp_r}*${__rp_n} Call stack:"
		for (( i = ${#FUNCNAME[@]} - 1; i > 0; i-- )); do
			printf ' %s*%s   %s, line %s: called %s\n' "${__rp_r}" "${__rp_n}" \
				"${BASH_SOURCE[i]##*/}" "${BASH_LINENO[i-1]}" "${FUNCNAME[i-1]}"
		done
		[[ -d ${S} ]] && echo " ${__rp_r}*${__rp_n} S: '${S}'"
		echo
	} >&2
	if [[ -d ${T}/logging ]]; then
		printf 'ERROR %s\n' "${CATEGORY}/${PF} failed (${EBUILD_PHASE} phase): ${*}" >> "${T}/logging/${EBUILD_PHASE:-other}"
		: >> "${T}/.die"
	fi
	if [[ ${EBUILD_PHASE} && ${EBUILD_PHASE} != depend ]]; then
		for i in ${EBUILD_DEATH_HOOKS}; do ${i} "$@" >&2 1>&2; done
	fi
	[[ ${EBUILD_MASTER_PID} && ${BASHPID} != "${EBUILD_MASTER_PID}" ]] && kill -s SIGTERM "${EBUILD_MASTER_PID}"
	exit 1
}
assert() {
	local x st="${PIPESTATUS[*]}"
	__rp_eapi 9 && die "assert is banned in EAPI ${EAPI}"
	for x in ${st}; do [[ ${x} == 0 ]] || die "$@"; done
}
nonfatal() { PORTAGE_NONFATAL=1 "$@"; }
# A helper that fails ends the phase by itself. One that could not even do that must not go unnoticed.
__rp_helper() {
	local s=$?
	[[ ${s} == 0 || ${PORTAGE_NONFATAL} == 1 || -e ${T}/.die ]] || die "$1 broke with status ${s}"
	return ${s}
}
__rp_x=( "${__rp_bin}"/* ); __RP_HELPERS="${__rp_x[*]##*/}"; unset __rp_x
for __rp_x in ${__RP_HELPERS}; do eval "${__rp_x}() { command ${__rp_x} \"\$@\"; __rp_helper ${__rp_x}; }"; done
register_die_hook() { local x; for x; do has "${x}" ${EBUILD_DEATH_HOOKS} || export EBUILD_DEATH_HOOKS+=" ${x}"; done; }
register_success_hook() { local x; for x; do has "${x}" ${EBUILD_SUCCESS_HOOKS} || export EBUILD_SUCCESS_HOOKS+=" ${x}"; done; }

# ---- small helpers ----------------------------------------------------------
has() {
	local x needle=$1; shift
	for x; do [[ ${x} == "${needle}" ]] && return 0; done
	return 1
}
contains_word() { [[ $1 && $1 != *[[:space:]]* && " ${*:2} " == *[[:space:]]"$1"[[:space:]]* ]]; }
in_iuse() { [[ $1 && " ${IUSE_EFFECTIVE} " == *" $1 "* ]]; }
use() {
	local u=$1 want=0
	[[ ${u} == !* ]] && u=${u#!} want=1
	if [[ ${EBUILD_PHASE} == depend ]]; then
		die "use() called during metadata generation: ${1}"
	elif __rp_eapi 5 && [[ ${IUSE_EFFECTIVE} && ${EMERGE_FROM} != binary && ! ${_IN_INSTALL_QA_CHECK} ]] && ! in_iuse "${u}"; then
		die "USE Flag '${u}' not in IUSE for ${CATEGORY}/${PF}"
	fi
	if [[ " ${USE} " == *" ${u} "* ]]; then return ${want}; else return $(( ! want )); fi
}
usev() {
	__rp_eapi 8 || [[ $# -le 1 ]] || die "usev with two arguments needs EAPI 8"
	if use "$1"; then echo "${2-${1#!}}"; return 0; fi
	return 1
}
usex() { if use "$1"; then echo "${2-yes}$4"; else echo "${3-no}$5"; fi; return 0; }
__rp_use_opt() { # YES NO FLAG [NAME [VALUE]]
	local yes=$1 no=$2 name=${4:-${3#!}} value=
	[[ $3 ]] || { echo "!!! use_${yes}() called without a parameter." >&2; return 1; }
	[[ $# -ge 5 ]] && value="=$5"
	if use "$3"; then echo "--${yes}-${name}${value}"; return 0; fi
	echo "--${no}-${name}"; return 1
}
use_with() { __rp_use_opt with without "$@"; }
use_enable() { __rp_use_opt enable disable "$@"; }
get_libdir() { local v="LIBDIR_${ABI}"; if [[ ${ABI} && ${!v} ]]; then echo "${!v}"; else echo lib; fi; }
if [[ ${EAPI:-0} == [0-7] ]]; then
	hasv() { has "$@" && echo "$1"; }
	hasq() { has "$@"; }
	useq() { use "$@"; }
fi
pipestatus() {
	local -a st=( "${PIPESTATUS[@]}" ); local x r=0
	[[ $# -gt 0 && ( $# -gt 1 || $1 != -v ) ]] && die "usage: pipestatus [-v]"
	[[ $1 == -v ]] && echo "${st[@]}"
	for x in "${st[@]}"; do (( x )) && r=${x}; done
	return "${r}"
}
edo() { einfo "${*@Q}"; "$@" || die -n "Failed to run command: ${1}"; }
if ! __rp_eapi 9; then
	# Only EAPI 9 has these two; before that they come from eclasses.
	unset -f pipestatus edo
fi

# ---- versions ---------------------------------------------------------------
__rp_ver_split() { # fills comp: separator, component, separator, ...
	local v=$1 s c LC_ALL=C
	s=${v%%[a-zA-Z0-9]*}; comp=( "${s}" ); v=${v:${#s}}
	while [[ ${v} ]]; do
		if [[ ${v} == [0-9]* ]]; then c=${v%%[^0-9]*}; else c=${v%%[^a-zA-Z]*}; fi
		v=${v:${#c}}; s=${v%%[a-zA-Z0-9]*}; v=${v:${#s}}
		comp+=( "${c}" "${s}" )
	done
}
__rp_ver_range() { # RANGE MAX -> start end
	[[ $1 =~ ^([0-9]+)(-([0-9]*))?$ ]] || die "version range ${1@Q} is not valid"
	start=${BASH_REMATCH[1]}
	if [[ ${BASH_REMATCH[2]} ]]; then end=${BASH_REMATCH[3]:-$2}; else end=${start}; fi
	(( start <= end || end == $2 )) || die "version range ${1@Q}: end before start"
	(( end > $2 )) && end=$2
	return 0
}
ver_cut() {
	local -a comp; local start end IFS=
	__rp_ver_split "${2-${PV}}"
	__rp_ver_range "$1" $(( ${#comp[@]} / 2 ))
	(( start > 0 )) && start=$(( start * 2 - 1 ))
	(( end * 2 - start > 0 )) && echo "${comp[*]:start:end*2-start}" || echo
}
ver_rs() {
	local -a comp; local start end i v IFS=
	(( $# & 1 )) && v=${!#} && set -- "${@:1:$#-1}" || v=${PV}
	__rp_ver_split "${v}"
	while (( $# >= 2 )); do
		__rp_ver_range "$1" $(( ${#comp[@]} / 2 - 1 ))
		for (( i = start * 2; i <= end * 2; i += 2 )); do
			[[ ${i} == 0 && -z ${comp[0]} ]] || comp[i]=$2
		done
		shift 2
	done
	echo "${comp[*]}"
}
ver_test() {
	local a op b
	case $# in
		2) a=${PVR} op=$1 b=$2 ;;
		3) a=$1 op=$2 b=$3 ;;
		*) die "ver_test: bad number of arguments" ;;
	esac
	[[ ${op} == -@(eq|ne|lt|le|gt|ge) ]] || die "ver_test: invalid operator ${op}"
	"${__RP_SELF}" @ver "${a}" "${op}" "${b}"
	case $? in 0) return 0 ;; 1) return 1 ;; *) die "ver_test: cannot compare ${a@Q} and ${b@Q}" ;; esac
}
ver_replacing() {
	local v
	case ${EBUILD_PHASE} in depend|prerm|postrm) die "ver_replacing is not meaningful in the ${EBUILD_PHASE} phase" ;; esac
	for v in ${REPLACING_VERSIONS}; do ver_test "${v}" "$@" && return 0; done
	return 1
}

# ---- questions to the package manager ---------------------------------------
__rp_query() { # has_version|best_version [-b|-d|-r|--host-root] ATOM
	local what=$1 root=${ROOT} ; shift
	case $1 in
		-r) shift ;;
		-d) root=${SYSROOT}; shift ;;
		-b|--host-root) root=${BROOT:-/}; shift ;;
	esac
	[[ $# == 1 ]] || die "${what}: exactly one atom is needed"
	"${__RP_SELF}" @query "${what}" "${root:-/}" "$1"
	local r=$?
	(( r > 1 )) && die "${what}: bad atom ${1@Q}"
	return ${r}
}
has_version() { __rp_query has_version "$@"; }
best_version() { __rp_query best_version "$@"; }
portageq() {
	local cmd=$1; shift
	case ${cmd} in
		envvar) local v; for v; do [[ ${v} == -v ]] || echo "${!v}"; done ;;
		has_version|best_version) "${__RP_SELF}" @query "${cmd}" "$1" "$2" ;;
		*) "${__RP_SELF}" portageq "${cmd}" "$@" ;;
	esac
}

# ---- sandbox ----------------------------------------------------------------
__rp_sb() { local v="SANDBOX_$1" p; shift; for p; do export "${v}=${!v}${!v:+:}${p}"; done; }
addread() { __rp_sb READ "$@"; }
addwrite() { __rp_sb WRITE "$@"; }
adddeny() { __rp_sb DENY "$@"; }
addpredict() { __rp_sb PREDICT "$@"; }

# ---- where things go --------------------------------------------------------
into() {
	if [[ $1 == / ]]; then export __E_DESTTREE=; else export __E_DESTTREE=$1; fi
	[[ ${EAPI} == [0-6] ]] && export DESTTREE=${__E_DESTTREE}
	return 0
}
insinto() {
	if [[ $1 == / ]]; then export __E_INSDESTTREE=; else export __E_INSDESTTREE=$1; fi
	[[ ${EAPI} == [0-6] ]] && export INSDESTTREE=${__E_INSDESTTREE}
	return 0
}
exeinto() { if [[ $1 == / ]]; then export __E_EXEDESTTREE=; else export __E_EXEDESTTREE=$1; fi; return 0; }
docinto() { if [[ $1 == / || $1 == . ]]; then export __E_DOCDESTTREE=; else export __E_DOCDESTTREE=$1; fi; return 0; }
insopts() { export INSOPTIONS="$*"; }
diropts() { export DIROPTIONS="$*"; }
exeopts() { export EXEOPTIONS="$*"; }
libopts() { export LIBOPTIONS="$*"; }
__rp_paths() { # ARRAY SKIPARRAY ARGUMENTS
	local -n list=$1
	local -n skip=$2
	shift 2
	if [[ $1 == -x ]]; then shift; skip+=( "${@/#/${EPREFIX}}" ); else list+=( "${@/#/${EPREFIX}}" ); fi
	return 0
}
docompress() { __rp_paths PORTAGE_DOCOMPRESS PORTAGE_DOCOMPRESS_SKIP "$@"; }
dostrip() { __rp_eapi 7 || die "dostrip needs EAPI 7"; __rp_paths PORTAGE_DOSTRIP PORTAGE_DOSTRIP_SKIP "$@"; }

einstalldocs() (
	local f
	if ! declare -p DOCS &>/dev/null; then
		for f in README* ChangeLog AUTHORS NEWS TODO CHANGES THANKS BUGS FAQ CREDITS CHANGELOG; do
			[[ -f ${f} && -s ${f} ]] && { docinto /; dodoc "${f}"; }
		done
	elif [[ ${DOCS@a} == *a* ]]; then
		[[ ${#DOCS[@]} -gt 0 ]] && { docinto /; dodoc -r "${DOCS[@]}"; }
	elif [[ ${DOCS} ]]; then
		docinto /; dodoc -r ${DOCS}
	fi
	if [[ ${HTML_DOCS@a} == *a* ]]; then
		[[ ${#HTML_DOCS[@]} -gt 0 ]] && { docinto html; dodoc -r "${HTML_DOCS[@]}"; }
	elif [[ ${HTML_DOCS} ]]; then
		docinto html; dodoc -r ${HTML_DOCS}
	fi
	return 0
)

# ---- sources ----------------------------------------------------------------
unpack() {
	local f src base ext bz=${PORTAGE_BUNZIP2_COMMAND:-${PORTAGE_BZIP2_COMMAND:-bzip2}}
	local -x XZ_OPT="-T${__RP_JOBS:-1}"
	bz=${bz%% *}
	[[ $# -gt 0 ]] || die "unpack: nothing to unpack"
	for f; do
		case ${f} in
			./*) src=${f} ;;
			/*) __rp_eapi 6 || die "unpack: absolute paths need EAPI 6: ${f}"; src=${f} ;;
			*/*) __rp_eapi 6 || die "unpack: relative paths must start with ./ in EAPI ${EAPI}"; src=${f} ;;
			*) src=${DISTDIR}/${f} ;;
		esac
		[[ -s ${src} ]] || die "unpack: ${f} does not exist or is empty"
		base=${src##*/} ext=${base##*.}
		[[ ${base} == *.[Tt][Aa][Rr].* ]] && ext=tar.${ext}
		__rp_eapi 6 && ext=${ext,,}
		case ${ext} in
			tar|tar.gz|tgz|tar.z|tar.Z|tar.lzma|tar.xz|txz|tar.bz|tar.bz2|tbz|tbz2|zip|ZIP|jar|gz|z|Z|bz|bz2|xz|lzma|a|deb) ;;
			7z|7Z|rar|RAR|lha|LHa|LHA|lzh)
				__rp_eapi 8 && { __vecho "=== Skipping unpack of ${f}"; continue; } ;;
			*) __vecho "=== Skipping unpack of ${f}"; continue ;;
		esac
		__vecho ">>> Unpacking ${f} to ${PWD}"
		case ${ext,,} in
			tar|tar.gz|tgz|tar.z|tar.lzma|tar.xz|txz) tar --warning=no-unknown-keyword -xof "${src}" ;;
			tar.bz|tar.bz2|tbz|tbz2) tar --warning=no-unknown-keyword -I "${bz}" -xof "${src}" ;;
			zip|jar) unzip -qo "${src}" </dev/null ;;
			gz|z) gzip -dc -- "${src}" > "${base%.*}" ;;
			bz|bz2) "${bz}" -dc -- "${src}" > "${base%.*}" ;;
			xz) xz -dc -- "${src}" > "${base%.*}" ;;
			lzma) xz -F lzma -dc -- "${src}" > "${base%.*}" ;;
			a|deb) ar x "${src}" ;;
			7z) 7z x -y "${src}" >/dev/null ;;
			rar) unrar x -idq -o+ "${src}" ;;
			lha|lzh) lha xfq "${src}" ;;
		esac || die "unpack: could not unpack ${f}"
	done
	find . -mindepth 1 -maxdepth 1 ! -type l -exec chmod -fR a+rX,u+w,g-w,o-w {} +
	return 0
}
eapply() {
	local -a opts=( -p1 ) files=() list; local x f split= dash=
	for x; do [[ ${x} == -- ]] && dash=1; done
	for x; do
		if [[ ${dash} && ! ${split} ]]; then
			if [[ ${x} == -- ]]; then split=1; else opts+=( "${x}" ); fi
		elif [[ ! ${dash} && ${x} == -* ]]; then
			[[ ${#files[@]} -gt 0 ]] && die "eapply: options must come before files"
			opts+=( "${x}" )
		else
			files+=( "${x}" )
		fi
	done
	[[ ${#files[@]} -gt 0 ]] || die "eapply: no files given"
	for x in "${files[@]}"; do
		list=( "${x}" )
		if [[ -d ${x} ]]; then
			mapfile -d '' -t list < <(LC_ALL=C; shopt -s nullglob; for f in "${x}"/*.{patch,diff}; do printf '%s\0' "${f}"; done | sort -z)
			[[ ${#list[@]} -gt 0 ]] || die "eapply: no *.patch or *.diff in ${x}"
			einfo "Applying patches from ${x} ..."
		fi
		for f in "${list[@]}"; do
			[[ -f ${f} ]] || die -n "eapply: no such file: ${f}" || return
			ebegin "Applying ${f##*/}"
			patch -f -g0 --no-backup-if-mismatch "${opts[@]}" < "${f}" > "${T}/.patch.out" 2>&1
			if ! eend $?; then
				cat "${T}/.patch.out" >&2
				die -n "eapply: ${f} does not apply"
				return 1
			fi
		done
	done
}
eapply_user() {
	[[ ${EBUILD_PHASE} == prepare ]] || die "eapply_user belongs in src_prepare"
	[[ -e ${T}/.user_patches ]] && return 0
	: > "${T}/.user_patches"
	local base=${PORTAGE_CONFIGROOT%/}/etc/portage/patches/${CATEGORY} d f applied=
	local -A seen=(); local -a names=() ; local n
	shopt -s nullglob
	for d in "${base}"/{${P}-${PR},${P},${PN}}{:${SLOT%/*},}; do
		for f in "${d}"/*.{patch,diff}; do
			n=${f##*/}; [[ ${seen[${n}]} ]] || { seen[${n}]=${f}; names+=( "${n}" ); }
		done
	done
	shopt -u nullglob
	[[ ${#names[@]} -gt 0 ]] || return 0
	while IFS= read -r n; do
		[[ -s ${seen[${n}]} ]] || continue
		eapply "${seen[${n}]}"; applied=1
		# What Portage writes down, too: the kernel manager compares it with the patches of today.
		[[ -d ${PORTAGE_BUILDDIR}/build-info ]] && printf '%s\0' "$(sha256sum < "${seen[${n}]}" | cut -d' ' -f1)" "${n}" >> "${PORTAGE_BUILDDIR}/build-info/user_patch.digests"
	done < <(printf '%s\n' "${names[@]}" | LC_ALL=C sort)
	[[ ${applied} ]] && ewarn "User patches applied."
	return 0
}

econf() {
	local src=${ECONF_SOURCE:-.} help x v prefix= libdir; local -a args=() extra
	[[ -f ${src}/configure ]] || die "no configure script found"
	[[ -x ${src}/configure ]] || die "configure is not executable"
	if [[ ${CONFIG_SHELL} && $(head -n1 "${src}/configure") =~ ^'#!'[[:space:]]*/bin/sh([[:space:]]|$) ]]; then
		x=$(stat -c %y "${src}/configure")
		sed -i "1s:^#![[:space:]]*/bin/sh:#!${CONFIG_SHELL}:" "${src}/configure" || die "cannot change the shell of configure"
		touch -d "${x}" "${src}/configure"
	fi
	if [[ -d ${BROOT}/usr/share/gnuconfig ]]; then
		while IFS= read -r -d '' x; do
			__vecho " * econf: updating ${x#"${WORKDIR}"/} with ${BROOT}/usr/share/gnuconfig/${x##*/}"
			cp -f "${BROOT}/usr/share/gnuconfig/${x##*/}" "${x}.$$" && mv -f "${x}.$$" "${x}"
		done < <(find "${WORKDIR}" -type f '(' -name config.guess -o -name config.sub ')' -print0)
	fi
	help=$("${src}/configure" --help 2>/dev/null)
	__rp_opt() { [[ ${help} == *"$1"[^A-Za-z0-9+_.-]* ]]; }
	__rp_eapi 8 && [[ ${help} == *--datarootdir* ]] && args+=( --datarootdir="${EPREFIX}/usr/share" )
	__rp_eapi 4 && __rp_opt --disable-dependency-tracking && args+=( --disable-dependency-tracking )
	__rp_eapi 5 && __rp_opt --disable-silent-rules && args+=( --disable-silent-rules )
	__rp_eapi 8 && __rp_opt --enable-shared && __rp_opt --enable-static && args+=( --disable-static )
	if __rp_eapi 6; then
		[[ ${help} == *--docdir* ]] && args+=( --docdir="${EPREFIX}/usr/share/doc/${PF}" )
		[[ ${help} == *--htmldir* ]] && args+=( --htmldir="${EPREFIX}/usr/share/doc/${PF}/html" )
	fi
	__rp_eapi 7 && __rp_opt --with-sysroot && args+=( --with-sysroot="${ESYSROOT:-/}" )
	v="LIBDIR_${ABI}"; [[ ${ABI} ]] && libdir=${!v}
	if [[ ${libdir} ]] && [[ " $*" != *" --libdir="* ]]; then
		for x; do [[ ${x} == --prefix=* ]] && prefix=${x#*=}; done
		for x; do [[ ${x} == --exec-prefix=* ]] && prefix=${x#*=}; done
		export CONF_PREFIX=${prefix:-${EPREFIX}/usr}
		[[ ${CONF_PREFIX} == /* ]] || CONF_PREFIX=/${CONF_PREFIX}
		x=${CONF_PREFIX}/${libdir#/}
		args+=( --libdir="${x//\/\//\/}" )
	fi
	eval "extra=( ${EXTRA_ECONF} )"
	set -- --prefix="${EPREFIX}/usr" ${CBUILD:+--build=${CBUILD}} --host="${CHOST}" ${CTARGET:+--target=${CTARGET}} \
		--mandir="${EPREFIX}/usr/share/man" --infodir="${EPREFIX}/usr/share/info" --datadir="${EPREFIX}/usr/share" \
		--sysconfdir="${EPREFIX}/etc" --localstatedir="${EPREFIX}/var/lib" "${args[@]}" "$@" "${extra[@]}"
	__vecho "${src}/configure" "${@@Q}"
	if ! "${src}/configure" "$@"; then
		[[ -s config.log ]] && printf '\n!!! Please attach the following file when seeking support:\n!!! %s\n' "${PWD}/config.log" >&2
		die -n "econf failed"
		return 1
	fi
}
einstall() { emake "$@" prefix="${ED%/}/usr" DESTDIR= install; }
__rp_eapi 6 && unset -f einstall
__rp_has_makefile() { [[ -f Makefile || -f GNUmakefile || -f makefile ]]; }

# ---- what a phase does when the ebuild does not say --------------------------
default_pkg_nofetch() {
	local x
	[[ ${A} ]] || return 0
	elog "The following files cannot be fetched for ${PN}:"
	for x in ${A}; do elog "   ${x}"; done
}
default_src_unpack() { [[ ! ${A} ]] || unpack ${A}; }
default_src_prepare() {
	__rp_eapi 6 || return 0
	if [[ ${PATCHES@a} == *a* ]]; then
		[[ ${#PATCHES[@]} -eq 0 ]] || if __rp_eapi 8; then eapply -- "${PATCHES[@]}"; else eapply "${PATCHES[@]}"; fi
	elif [[ ${PATCHES} ]]; then
		if __rp_eapi 8; then eapply -- ${PATCHES}; else eapply ${PATCHES}; fi
	fi
	eapply_user
}
default_src_configure() { [[ ! -x ${ECONF_SOURCE:-.}/configure ]] || econf; }
default_src_compile() { ! __rp_has_makefile || emake || die "emake failed"; }
default_src_test() {
	local t
	for t in check test; do
		if emake -j1 "${t}" -n &>/dev/null; then
			__vecho ">>> Test phase [${t}]: ${CATEGORY}/${PF}"
			emake "${t}" || die "Make ${t} failed. See above for details."
			return 0
		fi
	done
}
default_src_install() {
	if __rp_eapi 6; then
		! __rp_has_makefile || emake DESTDIR="${D}" install
		einstalldocs
	elif __rp_eapi 4; then
		! __rp_has_makefile || emake DESTDIR="${D}" install
		local d
		if ! declare -p DOCS &>/dev/null; then
			for d in README* ChangeLog AUTHORS NEWS TODO CHANGES THANKS BUGS FAQ CREDITS CHANGELOG; do
				[[ -s ${d} ]] && dodoc "${d}"
			done
		elif [[ ${DOCS@a} == *a* ]]; then dodoc "${DOCS[@]}"
		else dodoc ${DOCS}
		fi
	fi
	return 0
}
default() { "default_${EBUILD_PHASE_FUNC}" "$@"; }

# ---- eclasses ---------------------------------------------------------------
__rp_metavars="IUSE REQUIRED_USE DEPEND RDEPEND PDEPEND BDEPEND IDEPEND"
__rp_eapi 8 && __rp_metavars+=" PROPERTIES RESTRICT"
EXPORT_FUNCTIONS() { __rp_exports+=" $*"; }
inherit() {
	local -x ECLASS
	local __rp_name __rp_dir __rp_file __rp_exports __rp_v __rp_depth=$(( ${__rp_depth:-0} + 1 ))
	for __rp_name; do
		ECLASS=${__rp_name} __rp_file= __rp_exports=
		while IFS= read -r __rp_dir; do
			[[ -f ${__rp_dir}/${ECLASS}.eclass ]] && { __rp_file=${__rp_dir}/${ECLASS}.eclass; break; }
		done <<< "${__RP_ECLASS_DIRS}"
		[[ ${__rp_file} ]] || die "${ECLASS}.eclass could not be found by inherit()"
		# Each eclass starts with these unset; what it sets is collected apart from the ebuild's own.
		local -A __rp_saved=()
		for __rp_v in ${__rp_metavars}; do
			[[ -v ${__rp_v} ]] && __rp_saved[${__rp_v}]=${!__rp_v}
			unset -v "${__rp_v}"
		done
		source "${__rp_file}" || die "died sourcing ${__rp_file} in inherit()"
		for __rp_v in ${__rp_metavars}; do
			if [[ -v ${__rp_v} ]]; then
				local -n __rp_acc="E_${__rp_v}"
				__rp_acc+="${__rp_acc:+ }${!__rp_v}"
				unset -n __rp_acc
			fi
			unset -v "${__rp_v}"
			[[ -v __rp_saved[${__rp_v}] ]] && declare -g "${__rp_v}=${__rp_saved[${__rp_v}]}"
		done
		for __rp_v in ${__rp_exports}; do
			declare -F "${ECLASS}_${__rp_v}" >/dev/null || die "EXPORT_FUNCTIONS: ${ECLASS}_${__rp_v} is not defined"
			eval "${__rp_v}() { ${ECLASS}_${__rp_v} \"\$@\"; }"
		done
		[[ " ${INHERITED} " == *" ${ECLASS} "* ]] || export INHERITED+=" ${ECLASS}"
		(( __rp_depth == 1 )) && __rp_direct+=" ${ECLASS}"
	done
	return 0
}

# ---- recipes of Exherbo ------------------------------------------------------
if [[ ${__RP_FORMAT} == exheres ]]; then
	[[ ${__rp_phase} == depend ]] || __rp_x=" $(compgen -A function | tr '\n' ' ') "
	source "${__RP_DIR}/exheres.bash" || exit 1
	# Unlike the rest these go into the final copy, so that Portage can remove the package as well.
	[[ ${__rp_phase} == depend ]] || __exh_own=" $(compgen -A function | while IFS= read -r __rp_y; do [[ ${__rp_x} == *" ${__rp_y} "* ]] || echo "${__rp_y}"; done | tr '\n' ' ') "
	unset __rp_x
fi

# ---- keeping the environment between phases ---------------------------------
# Everything defined up to here is ours and stays out of the saved environment.
__rp_own=" $(compgen -A function | tr '\n' ' ') "
__rp_never=" A_ BASH BASHOPTS BASHPID BASH_ALIASES BASH_ARGC BASH_ARGV BASH_ARGV0 BASH_CMDS BASH_COMMAND BASH_COMPAT \
BASH_ENV BASH_EXECUTION_STRING BASH_LINENO BASH_LOADABLES_PATH BASH_MONOSECONDS BASH_REMATCH BASH_SOURCE BASH_SUBSHELL \
BASH_TRAPSIG BASH_VERSINFO BASH_VERSION BASH_XTRACEFD CDPATH COLUMNS COMP_WORDBREAKS COPROC DIRSTACK EBUILD_MASTER_PID \
EPOCHREALTIME EPOCHSECONDS EUID FUNCNAME FUNCNEST GLOBIGNORE GLOBSORT GROUPS HISTCMD HISTFILE HISTSIZE HOSTNAME HOSTTYPE \
IFS LINENO LINES MACHTYPE MAILCHECK MAPFILE OLDPWD OPTARG OPTERR OPTIND OSTYPE PIPESTATUS POSIXLY_CORRECT PPID PROMPT_COMMAND \
PS0 PS1 PS2 PS3 PS4 PWD RANDOM READLINE_LINE REPLY SECONDS SHELLOPTS SHLVL SRANDOM TIMEFORMAT TMOUT UID _ LD_PRELOAD \
SANDBOX_ACTIVE SANDBOX_BASHRC SANDBOX_LIB SANDBOX_ON SANDBOX_LOG SANDBOX_DEBUG_LOG SANDBOX_MESSAGE_PATH SANDBOX_PID \
SANDBOX_WORKDIR SANDBOX_VERSION PORTAGE_NONFATAL "
__rp_save() ( # [FINAL]: write the environment to standard output
	__rp_names=()
	while IFS= read -r __rp_x; do
		[[ ${__rp_x} == __@(rp|RP|E)_* || ${__rp_never} == *" ${__rp_x} "* || " ${__RP_KEEP} " == *" ${__rp_x} "* ]] && continue
		[[ $1 && ( ${__rp_x} == SANDBOX_* || ${__rp_x} == PATH ) ]] && continue
		__rp_names+=( "${__rp_x}" )
	done < <(compgen -A variable)
	# Names of the package are wanted in the final copy: other tools read them there.
	[[ $1 ]] && __rp_names+=( A CATEGORY PF PN PR PV P PVR )
	unset IFS
	unset __exh_more
	declare -p "${__rp_names[@]}" 2>/dev/null
	while IFS= read -r __rp_x; do
		__rp_x=${__rp_x#declare -* }
		[[ ${__rp_x} == __rp_* ]] && continue
		if [[ $1 && ${__exh_own} == *" ${__rp_x} "* ]]; then :
		elif [[ ${__rp_own} == *" ${__rp_x} "* ]]; then # an ebuild may have its own idea of a helper
			[[ " ${__RP_HELPERS} " == *" ${__rp_x} "* && $(declare -f "${__rp_x}") != *"__rp_helper ${__rp_x}"* ]] || continue
		fi
		if [[ $1 && ${__RP_FORMAT} == exheres ]]; then
			# Portage reads this without extended patterns. Functions that need them are put aside in a variable.
			__rp_y=$(declare -f "${__rp_x}")
			( shopt -u extglob; eval "${__rp_y}" ) 2>/dev/null || { __exh_more+=${__rp_y}$'\n'; continue; }
			if [[ ${__rp_x} == pkg_* ]] && ! declare -F "__exh_${__rp_x}" >/dev/null; then
				# Portage knows nothing of the variables these expect.
				__rp_y=${__rp_y/#"${__rp_x} ()"/"__exh_${__rp_x} ()"}
				__rp_y+=$'\n'"${__rp_x} () { __exh_vars; __exh_${__rp_x}; }"
			fi
			printf '%s\n' "${__rp_y}"
			continue
		fi
		declare -f "${__rp_x}"
	done < <(declare -F)
	[[ ${__exh_more} ]] && declare -p __exh_more
	true
)

# ---- running a phase --------------------------------------------------------
__rp_bashrcs() {
	local __rp_f
	while IFS= read -r __rp_f; do
		[[ ${__rp_f} && -r ${__rp_f} ]] || continue
		source "${__rp_f}" || die "error in ${__rp_f}"
	done <<< "${__RP_BASHRCS}"
}
__rp_run() { # FUNCTION, with the pre_ and post_ hooks a bashrc may define
	local f=$1
	declare -F "pre_${f}" >/dev/null && { "pre_${f}" || die "pre_${f} failed"; }
	"${f}"
	local r=$?
	declare -F "post_${f}" >/dev/null && { "post_${f}" || die "post_${f} failed"; }
	return ${r}
}
__rp_enter_source() {
	[[ ${__RP_FORMAT} == exheres ]] && { __exh_enter_source; return; }
	if [[ -d ${S} ]]; then
		cd "${S}" || die "cannot enter ${S}"
	else
		local p
		if [[ ! ${A} ]]; then
			for p in unpack prepare configure compile test install; do
				[[ " ${DEFINED_PHASES} " == *" ${p} "* ]] && die "The source directory '${S}' doesn't exist"
				[[ ${p} == "${EBUILD_PHASE}" ]] && break
			done
			cd "${WORKDIR}" || die "cannot enter ${WORKDIR}"
		else
			die "The source directory '${S}' doesn't exist"
		fi
	fi
}
__rp_metadata_line() { # NAME VALUE, whitespace squeezed
	local -a w; local IFS=$' \t\n'
	read -r -d '' -a w <<< "$2"
	[[ ${w[*]} ]] && printf '%s=%s\n' "$1" "${w[*]}"
	return 0
}

if [[ -f ${__RP_ENV} ]]; then
	# A saved environment first, then what the program says about this very phase on top of it.
	eval "$(for __rp_x in ${__RP_KEEP}; do [[ -v ${__rp_x} ]] && echo "__rp_k_${__rp_x}=\${${__rp_x}}"; done)"
	__rp_v=$(compgen -A variable __RP_)
	for __rp_x in ${__rp_v}; do eval "__rp_k_${__rp_x}=\${${__rp_x}}"; done
	for __rp_x in WRITE READ PREDICT DENY; do eval "__rp_s_${__rp_x}=\${SANDBOX_${__rp_x}}"; done
	__rp_f=$(declare -f)
	source "${__RP_ENV}" 2>"${T}/.env-errors" || die "cannot load the saved environment"
	[[ ${__exh_more} ]] && { shopt -s extglob; eval "${__exh_more}"; unset __exh_more; }
	eval "${__rp_f}"
	for __rp_x in ${__rp_v} ${__RP_KEEP}; do
		__rp_y=__rp_k_${__rp_x}
		[[ -v ${__rp_y} ]] && export "${__rp_x}=${!__rp_y}"
		unset "${__rp_y}"
	done
	# Rules an earlier phase added join the ones the sandbox started with.
	for __rp_x in WRITE READ PREDICT DENY; do
		__rp_y=__rp_s_${__rp_x} __rp_v=SANDBOX_${__rp_x} __rp_f=${!__rp_y}
		IFS=: read -r -a __rp_z <<< "${!__rp_v}"
		for __rp_v in "${__rp_z[@]}"; do
			[[ -z ${__rp_v} || :${__rp_f}: == *":${__rp_v}:"* ]] || __rp_f+=${__rp_f:+:}${__rp_v}
		done
		export "SANDBOX_${__rp_x}=${__rp_f}"
		unset "${__rp_y}"
	done
	unset __rp_v __rp_f __rp_x __rp_y __rp_z
	__rp_shell_options
	unset IFS
	[[ ${__RP_FORMAT} == exheres ]] && __exh_vars
else
	__rp_shell_options
	unset ${__rp_metavars} E_{IUSE,REQUIRED_USE,DEPEND,RDEPEND,PDEPEND,BDEPEND,IDEPEND,PROPERTIES,RESTRICT}
	unset DESCRIPTION HOMEPAGE SRC_URI LICENSE SLOT KEYWORDS PROPERTIES RESTRICT PATCHES DOCS HTML_DOCS S INHERITED __rp_direct
	PORTAGE_DOCOMPRESS=( "${EPREFIX}"/usr/share/{doc,info,man} )
	PORTAGE_DOCOMPRESS_SKIP=( "${EPREFIX}/usr/share/doc/${PF}/html" )
	PORTAGE_DOSTRIP=( / )
	[[ " ${__RP_RESTRICT} " == *" strip "* ]] && PORTAGE_DOSTRIP=()
	PORTAGE_DOSTRIP_SKIP=()
	INSOPTIONS=-m0644 EXEOPTIONS=-m0755 LIBOPTIONS=-m0644 DIROPTIONS=-m0755
	export INSOPTIONS EXEOPTIONS LIBOPTIONS DIROPTIONS
	umask 022
	EBUILD_MASTER_PID=${BASHPID}; trap 'exit 1' SIGTERM
	export S=${WORKDIR}/${P}
	if [[ ${__RP_FORMAT} == exheres ]]; then
		__exh_vars
		__exh_load
	else
		__rp_eapi 6 && shopt -s failglob
		source "${EBUILD}" || die "error sourcing ebuild"
		shopt -u failglob
	fi
	for __rp_x in ${__rp_metavars}; do
		__rp_y=E_${__rp_x}
		[[ -v ${__rp_x} || -v ${__rp_y} ]] || continue
		declare -g "${__rp_x}=${!__rp_x}${!__rp_y:+ ${!__rp_y}}"
		unset "${__rp_y}"
	done
	unset __rp_x __rp_y
	DEFINED_PHASES=
	for __rp_x in pkg_config src_configure src_compile pkg_info src_install pkg_nofetch pkg_postinst pkg_postrm \
			pkg_preinst src_prepare pkg_prerm pkg_pretend pkg_setup src_test src_unpack; do
		declare -F "${__rp_x}" >/dev/null && DEFINED_PHASES+=" ${__rp_x#*_}"
	done
	DEFINED_PHASES=$(printf '%s\n' ${DEFINED_PHASES} | LC_ALL=C sort | tr '\n' ' '); DEFINED_PHASES=" ${DEFINED_PHASES% }"
	export DEFINED_PHASES SLOT
	export S
	if [[ ${__rp_phase} == depend && ${__RP_FORMAT} == exheres ]]; then
		__exh_metadata >&"${__RP_META_FD}"
		exit 0
	fi
	if [[ ${__rp_phase} == depend ]]; then
		{
			[[ ${DEFINED_PHASES} == " " ]] && DEFINED_PHASES=-
			for __rp_x in BDEPEND DEFINED_PHASES DEPEND DESCRIPTION EAPI HOMEPAGE IDEPEND IUSE KEYWORDS LICENSE PDEPEND \
					PROPERTIES RDEPEND REQUIRED_USE RESTRICT SLOT SRC_URI; do
				__rp_metadata_line "${__rp_x}" "${!__rp_x}"
			done
			__rp_metadata_line INHERIT "$(printf '%s\n' ${__rp_direct} | LC_ALL=C sort -u)"
			__rp_metadata_line INHERITED "${INHERITED}"
		} >&"${__RP_META_FD}"
		exit 0
	fi
	# The values the package manager computed win over whatever the ebuild left in the environment.
	[[ ${__RP_RESTRICT} ]] && export PORTAGE_RESTRICT=${__RP_RESTRICT}
fi

umask 022
EBUILD_MASTER_PID=${BASHPID}; export EBUILD_MASTER_PID
trap 'exit 1' SIGTERM
[[ " ${FEATURES} " == *" ccache "* ]] || export CCACHE_DISABLE=1
for __rp_x in nofetch unpack prepare configure compile test install; do
	[[ ${__rp_x} == nofetch ]] && __rp_y=pkg_nofetch || __rp_y=src_${__rp_x}
	declare -F "${__rp_y}" >/dev/null || eval "${__rp_y}() { default; }"
	__rp_own+="$( [[ $(declare -f "${__rp_y}") == *$'{ \n    default\n}' ]] && echo "${__rp_y} ")"
done
unset __rp_x __rp_y
__rp_bashrcs

case ${__rp_phase} in
	pretend|setup|nofetch|preinst|postinst|prerm|postrm|config|info)
		__rp_x=pkg_${__rp_phase}
		if declare -F "${__rp_x}" >/dev/null; then
			cd "${__RP_DIR}/empty" 2>/dev/null || cd /
			__rp_run "${__rp_x}"
		elif [[ ${__rp_phase} == @(config|info) ]]; then
			ewarn "pkg_${__rp_phase}() is not defined: ${EBUILD##*/}"
		fi
		;;
	unpack)
		cd "${WORKDIR}" || die "cannot enter ${WORKDIR}"
		__vecho ">>> Unpacking source ..."
		[[ ${__RP_FORMAT} == exheres ]] && __exh_before_unpack
		__rp_run src_unpack
		__vecho ">>> Source unpacked in ${WORKDIR}"
		;;
	prepare)
		__rp_enter_source
		__vecho ">>> Preparing source in ${PWD} ..."
		__rp_run src_prepare
		[[ ${__RP_FORMAT} == exheres ]] && eapply_user
		__rp_eapi 6 && [[ ! -e ${T}/.user_patches ]] && die "eapply_user (or default) must be called in src_prepare()!"
		__vecho ">>> Source prepared."
		;;
	configure)
		__rp_enter_source
		__vecho ">>> Configuring source in ${PWD} ..."
		__rp_run src_configure
		__vecho ">>> Source configured."
		;;
	compile)
		__rp_enter_source
		__vecho ">>> Compiling source in ${PWD} ..."
		__rp_run src_compile
		__vecho ">>> Source compiled."
		;;
	test)
		__rp_enter_source
		addpredict /
		__vecho ">>> Test phase: ${CATEGORY}/${PF}"
		__rp_run src_test
		__vecho ">>> Completed testing ${CATEGORY}/${PF}"
		;;
	install)
		__rp_enter_source
		__vecho ">>> Install ${CATEGORY}/${PF} into ${D}"
		export __E_DESTTREE=/usr __E_INSDESTTREE= __E_EXEDESTTREE= __E_DOCDESTTREE=
		[[ ${EAPI} == [0-6] ]] && export DESTTREE=/usr INSDESTTREE=
		__rp_run src_install
		[[ ${__RP_FORMAT} == exheres ]] && __exh_after_install
		__vecho ">>> Completed installing ${CATEGORY}/${PF} into ${D}"
		# What the program needs to finish the image and the package's record.
		cd "${PORTAGE_BUILDDIR}/build-info" || die "no build-info"
		for __rp_x in DEFINED_PHASES FEATURES INHERITED IUSE SLOT KEYWORDS HOMEPAGE DESCRIPTION ASFLAGS CBUILD CC CFLAGS \
				CHOST CTARGET CXX CXXFLAGS EXTRA_ECONF EXTRA_EINSTALL EXTRA_MAKE LDFLAGS LIBCFLAGS LIBCXXFLAGS \
				QA_CONFIGURE_OPTIONS QA_DESKTOP_FILE QA_PREBUILT PROVIDES_EXCLUDE REQUIRES_EXCLUDE PKG_INSTALL_MASK \
				QA_SONAME_NO_SYMLINK QA_AM_MAINTAINER_MODE; do
			IFS=$' \t\n\r' read -r -d '' -a __rp_y <<< "${!__rp_x}"
			[[ ${#__rp_y[@]} -gt 0 ]] && echo "${__rp_y[*]}" > "${__rp_x}"
		done
		echo "${USE}" > USE
		echo "${EAPI:-0}" > EAPI
		for __rp_x in PORTAGE_DOCOMPRESS PORTAGE_DOCOMPRESS_SKIP PORTAGE_DOSTRIP PORTAGE_DOSTRIP_SKIP; do
			declare -n __rp_y2=${__rp_x}
			if [[ ${#__rp_y2[@]} -gt 0 ]]; then printf '%s\0' "${__rp_y2[@]}"; fi > "${T}/.${__rp_x}"
			unset -n __rp_y2
		done
		for __rp_x in QA_PRESTRIPPED QA_FLAGS_IGNORED QA_TEXTRELS QA_EXECSTACK QA_SONAME QA_DT_NEEDED QA_PREBUILT STRIP_MASK; do
			[[ -v ${__rp_x} ]] && { declare -n __rp_y2=${__rp_x}; echo "${__rp_y2[*]}" > "${T}/.${__rp_x}"; unset -n __rp_y2; }
		done
		unset __rp_x __rp_y
		__rp_save final > environment || die "cannot save the environment"
		;;
	install_qa)
		# Checks that come with the repositories and the system; each runs in its own subshell.
		cd "${D}" || die "no image"
		declare -A __rp_checks=()
		while IFS= read -r __rp_x; do
			for __rp_y in "${__rp_x}"/*; do
				[[ -f ${__rp_y} && ! ${__rp_checks[${__rp_y##*/}]} ]] && __rp_checks[${__rp_y##*/}]=${__rp_y}
			done
		done < <(printf '%s/install-qa-check.d\n' /usr/local/lib /usr/lib; while IFS= read -r __rp_x; do
				echo "${__rp_x%/eclass}/metadata/install-qa-check.d"; done <<< "${__RP_ECLASS_DIRS}")
		while IFS= read -r __rp_x; do
			[[ ${__rp_x} ]] || continue
			( _IN_INSTALL_QA_CHECK=1; source "${__rp_checks[${__rp_x}]}" || eerror "the check ${__rp_x} did not finish" )
		done < <(printf '%s\n' "${!__rp_checks[@]}" | LC_ALL=C sort)
		unset __rp_checks
		[[ -d ${D%/}/${D#/} ]] && die "files were installed into the image directory twice over: ${D%/}/${D#/}"
		for __rp_x in run var/run var/lock var/cache; do
			[[ -d ${ED%/}/${__rp_x} && $(find "${ED%/}/${__rp_x}" -mindepth 1 -print -quit) ]] \
				&& eqawarn "QA Notice: /${__rp_x} is not a place to install files to; it can be emptied at any time"
		done
		if [[ " ${FEATURES} " == *" multilib-strict "* && ${MULTILIB_STRICT_DIRS} && ${MULTILIB_STRICT_DENY} ]]; then
			__rp_seen=
			for __rp_x in ${MULTILIB_STRICT_DIRS}; do
				[[ -d ${ED}/${__rp_x} ]] || continue
				while IFS= read -r -d '' __rp_y; do
					[[ " ${QA_MULTILIB_PATHS[*]} " == *" ${__rp_y#"${ED%/}"/} "* ]] && continue
					file "${__rp_y}" | grep -Eq "${MULTILIB_STRICT_DENY}" && __rp_seen+=" ${__rp_y#"${ED%/}"}"
				done < <(find "${ED}/${__rp_x}" -maxdepth 1 -type f -print0)
			done
			[[ ${__rp_seen} ]] && die "multilib-strict: libraries of the wrong kind in${__rp_seen}"
		fi
		while IFS= read -r -d '' __rp_x; do
			eqawarn "QA Notice: anyone may write to ${__rp_x#"${D%/}"}"
		done < <(find "${D}" -type f -perm -2 -print0)
		unset __rp_seen
		;;
	*) die "unknown phase ${__rp_phase}" ;;
esac
__rp_x=$?
for __rp_y in ${EBUILD_SUCCESS_HOOKS}; do ${__rp_y}; done
if [[ ${__rp_phase} != @(nofetch|info|install_qa) ]]; then
	umask 002
	__rp_save > "${T}/environment.new" && mv -f "${T}/environment.new" "${T}/environment" || die "cannot save the environment"
	[[ ${__RP_ENV_OUT} ]] && { __rp_save final > "${__RP_ENV_OUT}" || die "cannot save the environment"; }
fi
: > "${T}/.phase-done"
exit 0
