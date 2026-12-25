# What an Exherbo recipe (exheres-0) expects of its surroundings. ebuild.bash reads this file when the
# package comes from such a repository; phases, sandbox, saved environment and records stay the same as
# for an ebuild. The program translates the metadata, and hands over the enabled options as Exherbo names
# them in __RP_OPTIONS.
#
# __RP_LAYOUT says where things go. "cross" is Exherbo's own layout, /usr/<target>/{bin,lib}. With "gentoo"
# the same recipes install to /usr/bin and /usr/lib64: paths are rewritten while a recipe is read, and what
# still ends up below /usr/<target> is moved at the end.
#
# Names starting with __exh_ belong to this file.

shopt -s extglob globstar
unset BASH_COMPAT

# ---- failure ----------------------------------------------------------------
# Alone in an exheres "nonfatal" also reaches functions like edo and econf.
__exh_fail() { [[ ${PORTAGE_NONFATAL} == 1 ]] || die "$@"; echo "$*" >&2; return 247; }
alias die_unless_nonfatal='__exh_fail'
alias assert_unless_nonfatal='__exh_st="${PIPESTATUS[*]}"; [[ -z "${__exh_st//[ 0]/}" ]] || __exh_fail'
is_nonfatal() { [[ ${PORTAGE_NONFATAL} == 1 ]]; }
assert() { local x st="${PIPESTATUS[*]}"; for x in ${st}; do [[ ${x} == 0 ]] || die "$@"; done; }
illegal_in_global_scope() { [[ ${EBUILD_PHASE} != depend ]] || die "${FUNCNAME[1]} must not be called in global scope"; }

ebuild_notice() { :; }
ebuild_section() { :; }
exlogfailure() { ewarn "${*:-something did not go as it should, the log says more}"; }
exsetscmrevision() { export SCM_REVISION=$1; }
exdirectory() { :; }
exvolatile() { :; }
expart() { :; }
canonicalise() { readlink -f "$@"; }

# ---- options ----------------------------------------------------------------
has() { local x want=$1; shift; for x in $@; do [[ ${x} == "${want}" ]] && return 0; done; return 1; }
hasq() { has "$@"; }
hasv() { has "$@" && echo "$1"; }
optionfmt() { local o=${1#!}; echo "${o#*([^:]):}"; }
optionq() {
	[[ $# -eq 1 ]] || die "optionq takes one argument"
	local o=${1#!}
	if [[ " ${OPTIONS} " == *" ${o} "* ]]; then [[ $1 != !* ]]; else [[ $1 == !* ]]; fi
}
option() {
	[[ $# -le 3 ]] || die "option takes at most three arguments"
	if optionq "$1"; then
		[[ -z $2 ]] || echo "$2"
		return 0
	fi
	[[ -z $3 ]] || echo "$3"
	return 1
}
optionv() { option "$1" "$(optionfmt "$1")"; }
option_with() { local o=${2:-$(optionfmt "$1")}; option "$1" "--with-${o}${3+=$3}" "--without-${o}"; }
option_enable() { local o=${2:-$(optionfmt "$1")}; option "$1" "--enable-${o}${3+=$3}" "--disable-${o}"; }
expecting_tests() {
	local kind=--any
	[[ $1 == --@(any|recommended|expensive) ]] && { kind=$1; shift; }
	if [[ ${kind} != --expensive && " ${FEATURES} " == *" test "* && " ${PORTAGE_RESTRICT} " != *" test "* ]]; then
		[[ -z $1 ]] || echo "$1"
		return 0
	fi
	[[ -z $2 ]] || echo "$2"
	return 1
}

# ---- target -----------------------------------------------------------------
exhost() {
	case $1 in
		--build|--target) echo "${CHOST}" ;;
		--is-native) [[ $2 == @(-q|--quiet) ]] || echo 0; return 0 ;;
		--tool-prefix) echo "${CHOST}-" ;;
		*) die "exhost does not know $1" ;;
	esac
}

# ---- versions ---------------------------------------------------------------
__exh_ver_split() { # fills comp: separator, component, separator, ...; "rc1" stays one component
	local v=$1 s c LC_ALL=C
	s=${v%%[a-zA-Z0-9]*}; comp=( "${s}" ); v=${v:${#s}}
	while [[ ${v} ]]; do
		if [[ ${v} == [0-9]* ]]; then c=${v%%[^0-9]*}; else c=${v%%[^a-zA-Z0-9]*}; fi
		v=${v:${#c}}; s=${v%%[a-zA-Z0-9]*}; v=${v:${#s}}
		comp+=( "${c}" "${s}" )
	done
}
ever() {
	local what=$1 v i a b; local -a comp; shift
	case ${what} in
		split|split_all|major|remainder|delete_all|is_scm) v=${1:-${PV}} ;;
		range|replace_all|delete) v=${2:-${PV}} ;;
		at_least) v=${2:-${PVR}} ;;
		replace) v=${3:-${PV}} ;;
		*) die "ever does not know ${what}" ;;
	esac
	case ${what} in
		is_scm) [[ ${v} == ?(*-)scm?(-r*) || ${v} == ?(*[.-])9999?(-r*) ]]; return ;;
		at_least)
			"${__RP_SELF}" @ver "$(__exh_ver "${v}")" -ge "$(__exh_ver "$1")"
			case $? in 0) return 0 ;; 1) return 1 ;; *) die "ever: cannot compare ${v} and $1" ;; esac ;;
	esac
	__exh_ver_split "${v}"
	local n=$(( ${#comp[@]} / 2 )) IFS=
	case ${what} in
		split|split_all)
			for (( i = 1; i < ${#comp[@]}; ++i )); do
				[[ -z ${comp[i]} || ( ${what} == split && i%2 -eq 0 ) ]] || { printf '%s%s' "${a:+ }" "${comp[i]}"; a=1; }
			done
			echo ;;
		major) echo "${comp[1]}" ;;
		remainder|range)
			[[ ${what} == remainder ]] && set -- 2-
			case $1 in
				*-*) a=${1%-*} b=${1#*-} ;;
				*) a=$1 b=$1 ;;
			esac
			a=${a:-1} b=${b:-${n}}
			(( b > n )) && b=${n}
			(( a > b )) || echo "${comp[*]:a*2-1:(b-a)*2+1}" ;;
		replace|delete)
			[[ ${what} == delete ]] && a= || a=$2
			(( $1 * 2 < ${#comp[@]} - 1 )) && comp[$1*2]=${a}
			echo "${comp[*]}" ;;
		replace_all|delete_all)
			[[ ${what} == delete_all ]] && a= || a=$1
			for (( i = 2; i < ${#comp[@]} - 1; i += 2 )); do [[ ${comp[i]} ]] && comp[i]=${a}; done
			echo "${comp[*]}" ;;
	esac
}
__exh_ver() { # the version as the rest of the system writes it
	local v=$1 r=
	[[ ${v} =~ ^(.*)(-r[0-9]+)$ ]] && v=${BASH_REMATCH[1]} r=${BASH_REMATCH[2]}
	[[ ${v} == scm ]] && v=9999
	v=${v/%-scm/.9999}
	[[ ${v} =~ ^(.*[0-9])-?((alpha|beta|pre|rc|p)[0-9]*.*)$ ]] && v=${BASH_REMATCH[1]}_${BASH_REMATCH[2]}
	echo "${v}${r}"
}

# ---- questions to the package manager ---------------------------------------
__exh_query() {
	illegal_in_global_scope
	local what=$1 root=${ROOT}; shift
	case $1 in --slash) root=/; shift ;; --root) shift ;; esac
	__RP_FORMAT=exheres "${__RP_SELF}" @query "${what}" "${root:-/}" "$1"
}
has_version() { __exh_query has_version "$@"; }
best_version() { __exh_query best_version "$@"; }

# ---- sandbox ----------------------------------------------------------------
# These are orders to sydbox. The sandbox here only knows about places to write to.
esandbox() {
	local what=$1 p; shift
	case ${what} in
		allow) for p; do addwrite "${p%%/\**}"; done ;;
		check|enabled*) return 1 ;;
		api) echo 0 ;;
		exec) "$@" ;;
		*) : ;;
	esac
}

# ---- building ---------------------------------------------------------------
nonfatal() { PORTAGE_NONFATAL=1 "$@"; }
edo() { echo "$@" >&2; "$@" || __exh_fail "$* failed"; }
expatch() {
	[[ ${EBUILD_PHASE} == prepare ]] || die "expatch belongs in src_prepare"
	local known= level=-p1 cmd n=0 f; local -a opts=()
	[[ $1 == --recognised-suffixes ]] && { known=1; shift; }
	for f; do
		if [[ ${f} == -p*([0-9]) ]]; then level=${f}; continue; fi
		if [[ ${f} == -+([^[:space:]]) ]]; then opts+=( "${f}" ); continue; fi
		if [[ -d ${f} ]]; then
			[[ $(shopt -s nullglob; echo "${f}"/*) ]] || die "expatch: nothing in ${f}"
			expatch --recognised-suffixes "${level}" "${opts[@]}" "${f}"/* || return 247
			(( ++n )); continue
		fi
		case ${f} in
			*.bz2) cmd="bzip2 -dc" ;;
			*.gz|*.Z|*.z) cmd="gzip -dc" ;;
			*.xz) cmd="xz -dc" ;;
			*.zip|*.ZIP|*.jar) cmd="unzip -p" ;;
			*.diff|*.patch) cmd=cat ;;
			*) [[ ${known} ]] && continue; cmd=cat ;;
		esac
		echo " * Applying ${f##*/} ..." >&2
		${cmd} -- "${f}" | patch -s -f "${level}" "${opts[@]}"
		[[ ${PIPESTATUS[*]} == "0 0" ]] || __exh_fail "${f} does not apply" || return 247
		(( ++n ))
	done
	[[ ${n} -gt 0 || ${known} ]] || __exh_fail "expatch: no patches were applied"
}
econf() {
	[[ ${EBUILD_PHASE} == configure ]] || die "econf belongs in src_configure"
	local src=${ECONF_SOURCE:-.} x prefix=/usr bin=/usr/bin lib=/usr/$(__exh_libdir); local -a hates=() given=() args=()
	[[ -x ${src}/configure ]] || { __exh_fail "no configure script for econf"; return; }
	if [[ -d /usr/share/gnuconfig ]]; then
		while IFS= read -r -d '' x; do
			cp -f "/usr/share/gnuconfig/${x##*/}" "${x}.$$" && mv -f "${x}.$$" "${x}"
		done < <(find "${WORKBASE}" -type f '(' -name config.guess -o -name config.sub ')' -print0)
	fi
	for x; do
		if [[ ${x} == --hates=* ]]; then hates+=( "${x#--hates=}" ); else given+=( "${x}" ); fi
	done
	[[ ${__RP_LAYOUT} == cross ]] && prefix=/usr/${CHOST} bin=/usr/${CHOST}/bin lib=/usr/${CHOST}/lib
	for x in --build="${CHOST}" --host="${CHOST}" --prefix="${prefix}" --bindir="${bin}" --sbindir="${bin}" --libdir="${lib}" \
			--datadir=/usr/share --datarootdir=/usr/share --docdir="/usr/share/doc/${PNVR}" --infodir=/usr/share/info \
			--mandir=/usr/share/man --sysconfdir=/etc --localstatedir=/var/lib --disable-dependency-tracking \
			--disable-silent-rules --enable-fast-install; do
		has "$(x=${x%%=*}; echo "${x#--}")" "${hates[@]}" || args+=( "${x}" )
	done
	echo ${ECONF_WRAPPER} "${src}/configure" "${args[@]}" "${given[@]}" >&2
	${ECONF_WRAPPER} "${src}/configure" "${args[@]}" "${given[@]}" || __exh_fail "econf failed"
}
unpack() {
	local maybe= f src base; [[ $1 == --if-compressed ]] && { maybe=1; shift; }
	for f; do
		src=${f}; [[ ${f} == */* ]] || src=${FETCHEDDIR}/${f}
		[[ -e ${src} ]] || die "unpack: ${f} does not exist"
		base=${src##*/}
		echo ">>> Unpacking ${base} to ${PWD}" >&2
		case ${base} in
			*.tar|*.tar.@(gz|Z|z|xz|lzma|zst)|*.@(tgz|txz)|*.crate) tar --warning=no-unknown-keyword -xof "${src}" ;;
			*.tar.bz2|*.tbz?(2)) tar --warning=no-unknown-keyword -I "${PORTAGE_BUNZIP2_COMMAND:-${PORTAGE_BZIP2_COMMAND:-bzip2}}" -xof "${src}" ;;
			*.zip|*.ZIP|*.jar) unzip -qo "${src}" </dev/null ;;
			*.gz|*.Z|*.z) gzip -dc -- "${src}" > "${base%.*}" ;;
			*.bz2|*.bz) bzip2 -dc -- "${src}" > "${base%.*}" ;;
			*.xz) xz -dc -- "${src}" > "${base%.*}" ;;
			*.lzma) xz -F lzma -dc -- "${src}" > "${base%.*}" ;;
			*.zst) zstd -dc -- "${src}" > "${base%.*}" ;;
			*.7z) 7z x -y "${src}" >/dev/null ;;
			*.rar|*.RAR) unrar x -idq -o+ "${src}" ;;
			*.lha|*.lzh) lha xfq "${src}" ;;
			*.a|*.deb) ar x "${src}" ;;
			*) [[ ${maybe} ]] || die "unpack: ${f} is of no known kind"; echo ">>> ${base} is left as it is" >&2 ;;
		esac || die "unpack: could not unpack ${f}"
	done
	find . -mindepth 1 -maxdepth 1 ! -type l -exec chmod -fR a+rX,u+w,g-w,o-w {} +
	return 0
}

# ---- installing -------------------------------------------------------------
eval "$(declare -f into insinto exeinto docinto | sed -E 's/^(into|insinto|exeinto|docinto) /__exh_\1 /')"
into() { __exh_into "$@"; dodir "$1"; }
insinto() { __exh_insinto "$@"; dodir "$1"; }
exeinto() { __exh_exeinto "$@"; dodir "$1"; }
docinto() { __exh_docinto "$@"; }
dolib() { dolib.so "$@"; }
__exh_here() { # HELPER NAME: the file comes from standard input
	[[ $# -eq 2 ]] || die "here${1#do} takes one argument"
	cat > "${TEMP}$2" || die "cannot write ${TEMP}$2"
	"$1" "${TEMP}$2"
}
herebin() { __exh_here dobin "$@"; }
heresbin() { __exh_here dosbin "$@"; }
hereins() { __exh_here doins "$@"; }
hereenvd() { __exh_here doenvd "$@"; }
hereconfd() { __exh_here doconfd "$@"; }
hereinitd() { __exh_here doinitd "$@"; }
dobanned() { :; } # stops recipes of the distribution itself from calling some tools
emagicdocs() {
	local d f p doc e done= old dest=${__E_DOCDESTTREE}
	old=$(shopt -p nocaseglob); shopt -s nocaseglob
	for d in "" "${DEFAULT_SRC_INSTALL_EXTRA_SUBDIRS[@]}"; do
		if [[ ${d} ]]; then
			[[ -d ${d} ]] || die "emagicdocs: ${d} is not a directory"
			pushd "${d}" >/dev/null; docinto "${d}"
		fi
		for f in README Change{,s,Log} AUTHORS NEWS TODO ABOUT THANKS {KNOWN_,}BUGS SUBMITTING HACKING FAQ CREDITS PKG-INFO \
				HISTORY PACKAGING MAINTAINER{,S} CONTRIBUT{E,ING,OR,ORS} RELEASE ANNOUNCE PORTING NOTES PROBLEMS NOTICE \
				"${DEFAULT_SRC_INSTALL_EXTRA_DOCS[@]}"; do
			for p in "${DEFAULT_SRC_INSTALL_EXTRA_PREFIXES[@]}" ""; do
				for doc in "${p}"*([[:digit:]])"${f}"{,+([._-])*}; do
					[[ -s ${doc} && ! -d ${doc} ]] || continue
					for e in "${DEFAULT_SRC_INSTALL_EXCLUDE[@]}"; do [[ ${doc} == ${e} ]] && continue 2; done
					dodoc "${doc}"; done=1
				done
			done
		done
		[[ -z ${d} ]] || { popd >/dev/null; __exh_docinto "${dest:-/}"; }
	done
	eval "${old}"
	return 0
}

# ---- what a phase does by itself ---------------------------------------------
default_pkg_pretend() { :; }
default_pkg_setup() { :; }
default_pkg_preinst() { :; }
default_pkg_postinst() { :; }
default_pkg_prerm() { :; }
default_pkg_postrm() { :; }
default_pkg_config() { :; }
default_pkg_info() { :; }
default_src_fetch_extra() { :; }
default_src_test_expensive() { :; }
default_src_unpack() { [[ -z ${ARCHIVES} ]] || unpack --if-compressed ${ARCHIVES}; }
default_src_prepare() { [[ -z ${DEFAULT_SRC_PREPARE_PATCHES[*]} ]] || expatch "${DEFAULT_SRC_PREPARE_PATCHES[@]}"; }
default_src_configure() {
	[[ -x ${ECONF_SOURCE:-.}/configure ]] || return 0
	local s
	econf "${DEFAULT_SRC_CONFIGURE_PARAMS[@]}" \
		$(for s in "${DEFAULT_SRC_CONFIGURE_OPTIONS[@]}"; do option ${s}; done) \
		$(for s in "${DEFAULT_SRC_CONFIGURE_OPTION_ENABLES[@]}"; do option_enable ${s}; done) \
		$(for s in "${DEFAULT_SRC_CONFIGURE_OPTION_WITHS[@]}"; do option_with ${s}; done) \
		$(for s in "${DEFAULT_SRC_CONFIGURE_TESTS[@]}"; do expecting_tests ${s}; done)
}
default_src_compile() { ! __rp_has_makefile || emake "${DEFAULT_SRC_COMPILE_PARAMS[@]}"; }
default_src_test() {
	local t
	__rp_has_makefile || return 0
	for t in check test; do
		make -j1 -n "${DEFAULT_SRC_TEST_PARAMS[@]}" "${t}" &>/dev/null || continue
		emake "${DEFAULT_SRC_TEST_PARAMS[@]}" "${t}"
		return
	done
	echo "no check or test target, there is nothing to test"
}
default_src_install() {
	if __rp_has_makefile; then
		make -j1 -n DESTDIR="${IMAGE}" "${DEFAULT_SRC_INSTALL_PARAMS[@]}" install &>/dev/null || die "the makefile has no install target"
		emake -j1 DESTDIR="${IMAGE}" "${DEFAULT_SRC_INSTALL_PARAMS[@]}" install
	fi
	emagicdocs
}

__exh_no_sources() { # nothing to unpack and no phase that would need a directory
	local p
	[[ -z ${ARCHIVES} ]] || return 1
	for p in unpack prepare configure compile test install; do [[ " ${DEFINED_PHASES} " == *" ${p} "* ]] && return 1; done
	return 0
}
__exh_enter_source() {
	S=${WORK}
	if [[ -d ${WORK} ]]; then cd "${WORK}"; return; fi
	if [[ ${EBUILD_PHASE} == @(configure|test) ]] || __exh_no_sources; then cd "${WORKBASE}"; return; fi
	die "the source directory '${WORK}' does not exist"
}

# ---- libraries: exlibs --------------------------------------------------------
__exh_id() { # NAME: its form in the name of a variable, in REPLY
	REPLY=${1//-/_D_}; REPLY=EXPARAM_${REPLY//./_O_}; REPLY=${REPLY//+/_P_}
}
exparam() { die "exparam works in exlibs only"; }
myexparam() {
	[[ ${CURRENT_EXLIB} ]] || die "myexparam works in exlibs only"
	local REPLY bool= v; __exh_id "${CURRENT_EXLIB}"
	[[ $1 == -b ]] && { bool=1; shift; }
	v=${1%%=*}
	if [[ ${v} == *\[\] ]]; then # an array that has to be given
		eval "${REPLY}__names+=' ${v}'"
		return 0
	fi
	local -n names=${REPLY}__names bools=${REPLY}__bools value=${REPLY}__${v}
	if [[ $1 == *=\[ && $# -gt 1 ]]; then
		names+=" ${v}[]"
		if [[ ! -v value && ${value@a} != *a* ]]; then
			shift
			local -a a=()
			while [[ $# -gt 1 ]]; do a+=( "$1" ); shift; done
			[[ $1 == \] ]] || die "myexparam ${v}: no closing ]"
			declare -ga "${REPLY}__${v}=()"
			value=( "${a[@]}" )
		fi
	else
		names+=" ${v}"
		[[ -v value || $1 != *=* ]] || printf -v "${REPLY}__${v}" %s "${1#*=}"
	fi
	if [[ ${bool} ]]; then
		bools+=" ${v}"
		[[ ${value} == @(true|false) ]] || die "${v} of ${CURRENT_EXLIB}.exlib is either true or false"
	fi
	return 0
}
exparam_internal() { # EXLIB [-b NAME | -v VARIABLE NAME | NAME]; NAME[@], NAME[#], NAME[n] for arrays
	local __exh_x=$1 REPLY __exh_to= __exh_n __exh_i; shift
	__exh_id "${__exh_x}"
	local -n __exh_names=${REPLY}__names
	if [[ $1 == -b ]]; then
		[[ $# -eq 2 ]] || die "exparam -b takes one name"
		__exh_n=${REPLY}__$2
		[[ ${!__exh_n} == true ]]; return
	fi
	[[ $1 == -v ]] && { __exh_to=$2; shift 2; }
	[[ $# -eq 1 ]] || die "exparam takes one name"
	__exh_n=${1%%\[*}
	if [[ $1 == *\[*\] ]]; then
		has "${__exh_n}[]" ${__exh_names} || die "${__exh_x}.exlib has no array ${__exh_n}"
		local -n __exh_value=${REPLY}__${__exh_n}
		__exh_i=${1#*\[} __exh_i=${__exh_i%\]}
		case ${__exh_i} in
			'#') if [[ ${__exh_to} ]]; then printf -v "${__exh_to}" %s "${#__exh_value[@]}"; else echo "${#__exh_value[@]}"; fi ;;
			'*'|'@') if [[ ${__exh_to} ]]; then eval "${__exh_to}=( \"\${__exh_value[@]}\" )"; else echo "${__exh_value[*]}"; fi ;;
			*) if [[ ${__exh_to} ]]; then printf -v "${__exh_to}" %s "${__exh_value[__exh_i]}"; else echo "${__exh_value[__exh_i]}"; fi ;;
		esac
	else
		has "${__exh_n}" ${__exh_names//\[\]/} || die "${__exh_x}.exlib has no ${__exh_n}"
		__exh_n=${REPLY}__${__exh_n}
		if [[ ${__exh_to} ]]; then printf -v "${__exh_to}" %s "${!__exh_n}"; else echo "${!__exh_n}"; fi
	fi
}
export_exlib_phases() {
	local p
	[[ ${CURRENT_EXLIB} ]] || die "export_exlib_phases works in exlibs only"
	for p; do eval "${p}() { ${CURRENT_EXLIB}_${p} \"\$@\"; }"; done
}
__exh_text() { # FILE: the recipe as it is going to be read, in REPLY
	REPLY=$(<"$1")
	[[ ${__RP_LAYOUT} == cross ]] && return
	local t v lib=${__exh_lib:=$(__exh_libdir)}
	for t in '$(exhost --target)' '$(exhost --build)' '${CHOST}' '${host}' '${target}'; do
		[[ ${REPLY} == *"usr/${t}"* ]] || continue
		# These belong in /usr/lib whatever the word size.
		for v in systemd tmpfiles.d sysusers.d udev modules-load.d modules firmware python modprobe.d sysctl.d binfmt.d environment.d \
				ocf dracut kernel; do
			REPLY=${REPLY//"usr/${t}/lib/${v}"/"usr/lib/${v}"}
		done
		REPLY=${REPLY//"usr/${t}/libexec"/usr/libexec}
		REPLY=${REPLY//"usr/${t}/lib"/"usr/${lib}"}
		REPLY=${REPLY//"usr/${t}"/usr}
	done
	for t in '$(exhost --target)' '${CHOST}' '${host}' '${target}'; do # Meson wants them relative to the prefix
		for v in bindir=:bin sbindir=:sbin includedir=:include libexecdir=:libexec libdir=:lib; do
			REPLY=${REPLY//"${v%:*}${t}/${v#*:}"/"${v%:*}$([[ ${v} == libdir* ]] && echo "${lib}" || echo "${v#*:}")"}
		done
	done
	REPLY=${REPLY//"INSTALL_LIBDIR:STRING='lib'"/"INSTALL_LIBDIR:STRING='${lib}'"}
}
__exh_libdir() { [[ ${__RP_LAYOUT} == cross ]] && echo lib || { local v=LIBDIR_${ABI:-${DEFAULT_ABI}}; echo "${!v:-lib}"; }; }
require() {
	local __exh_e __exh_open __exh_v __exh_all= __exh_file __exh_dir REPLY
	local -a __exh_a
	while [[ $# -gt 0 ]]; do
		if [[ $1 == +(\[) ]]; then
			[[ ${__exh_e} ]] || die "require: $1 without an exlib in front of it"
			__exh_open=$1; shift
			__exh_id "${__exh_e}"
			while [[ $# -gt 0 && $1 != "${__exh_open//\[/\]}" ]]; do
				__exh_v=${1%%=*}
				unset -v "${REPLY}__${__exh_v}"
				if [[ ${1#*=} == "${__exh_open}" ]]; then
					shift; __exh_a=()
					while [[ $# -gt 0 && $1 != "${__exh_open//\[/\]}" ]]; do __exh_a+=( "$1" ); shift; done
					[[ $# -gt 0 ]] || die "require ${__exh_e}: ${__exh_v} is never closed"
					eval "declare -ga ${REPLY}__${__exh_v}; ${REPLY}__${__exh_v}=( \"\${__exh_a[@]}\" )"
				else
					printf -v "${REPLY}__${__exh_v}" %s "${1#*=}"
				fi
				shift
			done
			[[ $# -gt 0 ]] || die "require ${__exh_e}: ${__exh_open} is never closed"
		else
			__exh_e=$1 __exh_all+=" $1"
		fi
		shift
	done
	for __exh_e in ${__exh_all}; do
		__exh_file=
		while IFS= read -r __exh_dir; do # the last one wins: a package's own come after the shared ones
			[[ -f ${__exh_dir}/${__exh_e}.exlib ]] && __exh_file=${__exh_dir}/${__exh_e}.exlib
		done <<< "${__RP_ECLASS_DIRS}"
		[[ ${__exh_file} ]] || die "${__exh_e}.exlib does not exist"
		__exh_read "${__exh_e}" "${__exh_file}"
	done
}
__exh_read() { # EXLIB FILE
	local __exh_saved=${CURRENT_EXLIB} __exh_v REPLY
	local -A __exh_kept=()
	export CURRENT_EXLIB=$1
	alias exparam="exparam_internal $1"
	__exh_id "$1"; unset -v "${REPLY}__names" "${REPLY}__bools"
	for __exh_v in DEPENDENCIES MYOPTIONS; do # what each exlib says is collected apart from the recipe's own
		[[ -v ${__exh_v} ]] && __exh_kept[${__exh_v}]=${!__exh_v}
		unset -v "${__exh_v}"
	done
	__exh_text "$2"
	source <(printf '%s\n' "${REPLY}") || die "error in $2"
	for __exh_v in DEPENDENCIES MYOPTIONS; do
		[[ ${!__exh_v} ]] && declare -g "__exh_all_${__exh_v}+= ( ${!__exh_v}"$'\n'" )"
		unset -v "${__exh_v}"
		[[ -v __exh_kept[${__exh_v}] ]] && declare -g "${__exh_v}=${__exh_kept[${__exh_v}]}"
	done
	[[ " ${INHERITED} " == *" $1 "* ]] || export INHERITED+=" $1"
	export CURRENT_EXLIB=${__exh_saved}
	if [[ ${CURRENT_EXLIB} ]]; then alias exparam="exparam_internal ${CURRENT_EXLIB}"; else unalias exparam; fi
}

# ---- variables, set again for every phase ---------------------------------------
__exh_tool() { # VARIABLE NAME [OTHER NAME]: unless the user has chosen
	local v=$1 n; shift
	[[ -z ${!v} ]] || { export "${v?}"; return; }
	for n; do type -P "${CHOST}-${n}" >/dev/null && { export "${v}=${CHOST}-${n}"; return; }; done
	export "${v}=$1"
}
__exh_vars() {
	export EXHERES_PHASE=${EBUILD_PHASE/#depend/metadata} FILESYSTEM_LAYOUT=${__RP_LAYOUT}
	[[ ${REPOSITORY@a} == *r* ]] || export REPOSITORY=${PORTAGE_REPO_NAME} # Portage has one of its own
	export PNV=${PN}-${PV} PNVR=${PN}-${PVR} WORKBASE=${WORKDIR} TEMP=${T}/ IMAGE=${D%/}/ ROOT=${ROOT%/}/ FILES=${FILESDIR}
	export FETCHEDDIR=${DISTDIR} ARCHIVES=${A} REPODIR=${__RP_REPODIR} EXJOBS=1
	[[ -v __RP_OPTIONS ]] && export OPTIONS=${__RP_OPTIONS}
	export REPLACING_IDS REPLACED_BY_ID LIBDIR=$(__exh_libdir)
	REPLACING_IDS=$(for v in ${REPLACING_VERSIONS}; do echo "${CATEGORY}/${PN}-${v}:${SLOT}::installed"; done)
	REPLACED_BY_ID=${REPLACED_BY_VERSION:+${CATEGORY}/${PN}-${REPLACED_BY_VERSION}:${SLOT}::installed}
	[[ " ${MAKEOPTS} " =~ " "(-j|--jobs)[=\ ]?([0-9]+) ]] && EXJOBS=${BASH_REMATCH[2]}
	local v g
	# python_abis:3.13 is also PYTHON_ABIS="3.13", and so on for every group.
	for v in ${__RP_OPTION_GROUPS}; do printf -v "${v^^}" %s ""; export "${v^^}"; done
	for v in ${OPTIONS}; do
		[[ ${v} == *:* ]] || continue
		g=${v%%:*}; g=${g^^}
		printf -v "${g}" '%s%s' "${!g:+${!g} }" "${v#*:}"
	done
	[[ ${EBUILD_PHASE} == @(depend|prerm|postrm|preinst|postinst|config|info|pretend|nofetch) ]] && return
	__exh_tool CC gcc cc; __exh_tool CXX g++ c++; __exh_tool CPP cpp; __exh_tool FC gfortran; __exh_tool FORTRAN gfortran
	__exh_tool AR ar; __exh_tool AS as; __exh_tool LD ld; __exh_tool NM nm; __exh_tool OBJCOPY objcopy; __exh_tool OBJDUMP objdump
	__exh_tool RANLIB ranlib; __exh_tool READELF readelf; __exh_tool PKG_CONFIG pkg-config
	# Projects older than CMake 3.5 otherwise do not configure any more.
	export CMAKE_POLICY_VERSION_MINIMUM=${CMAKE_POLICY_VERSION_MINIMUM:-3.5}
	# Gentoo has other versions of these tools installed side by side.
	if [[ ${__RP_LAYOUT} == gentoo ]] && declare -F autotools_select_versions >/dev/null; then
		autotools_select_versions() {
			local v
			if [[ -z ${WANT_AUTOCONF} && ${SUPPORTED_AUTOCONF[*]} != none ]]; then
				export WANT_AUTOCONF=2.5
				[[ " ${SUPPORTED_AUTOCONF[*]} " != *" 2.7 "* ]] && type -P autoconf-2.69 >/dev/null && WANT_AUTOCONF=2.69
			fi
			if [[ -z ${WANT_AUTOMAKE} && ${SUPPORTED_AUTOMAKE[*]} != none ]]; then
				export WANT_AUTOMAKE=latest
				for v in $(printf '%s\n' "${SUPPORTED_AUTOMAKE[@]}" | sort -rV); do
					type -P "automake-${v}" >/dev/null && { WANT_AUTOMAKE=${v}; break; }
				done
			fi
			echo "Using autoconf ${WANT_AUTOCONF}, automake ${WANT_AUTOMAKE}"
		}
	fi
	g=${CHOST//[-.]/_}
	export CROSS_COMPILE_TARGETS=${CHOST} "${g}_CFLAGS=${CFLAGS}" "${g}_CXXFLAGS=${CXXFLAGS}" "${g}_CPPFLAGS=${CPPFLAGS}" "${g}_LDFLAGS=${LDFLAGS}"
	# Recipes call tools by the target's name. That has to be what the user chose, or anything the system has.
	if [[ ! -d ${T}/tools ]]; then
		mkdir -p "${T}/tools"
		for v in cc:CC:gcc c++:CXX:g++ cpp:CPP gcc g++ gfortran:FC ar:AR as:AS ld:LD nm:NM ranlib:RANLIB strip:STRIP \
				objcopy:OBJCOPY objdump:OBJDUMP readelf:READELF pkg-config:PKG_CONFIG python; do
			local -a a; IFS=: read -r -a a <<< "${v}"
			v=${CHOST}-${a[0]} g=
			[[ ${a[1]} ]] && g=${!a[1]}
			if [[ ${g} && ${g} != "${CHOST}"-* ]]; then
				printf '#!/bin/sh\nexec %s "$@"\n' "${g}" > "${T}/tools/${v}" && chmod +x "${T}/tools/${v}"
			elif ! type -P "${v}" >/dev/null; then
				g=$([[ ${a[2]} ]] && type -P "${CHOST}-${a[2]}" || type -P "${a[0]}") && ln -s "${g}" "${T}/tools/${v}"
			fi
		done
	fi
	[[ :${PATH}: == *":${T}/tools:"* ]] || export PATH=${T}/tools:${PATH}
}

# ---- reading the recipe -----------------------------------------------------------
__exh_load() {
	local REPLY v __exh_lib
	unset SUMMARY DOWNLOADS LICENCES PLATFORMS MYOPTIONS DEPENDENCIES __exh_all_DEPENDENCIES __exh_all_MYOPTIONS CURRENT_EXLIB
	unset DEFAULT_SRC_{PREPARE_PATCHES,CONFIGURE_{PARAMS,OPTIONS,OPTION_ENABLES,OPTION_WITHS,TESTS},COMPILE_PARAMS,TEST_PARAMS}
	unset DEFAULT_SRC_INSTALL_{PARAMS,EXTRA_DOCS,EXTRA_PREFIXES,EXTRA_SUBDIRS,EXCLUDE} UPSTREAM_{CHANGELOG,DOCUMENTATION,RELEASE_NOTES}
	export WORK=${WORKBASE}/${PNV}
	[[ ${__RP_PROFILE} ]] && eval "${__RP_PROFILE}"
	shopt -u failglob
	__exh_text "${EBUILD}"
	source <(printf '%s\n' "${REPLY}") || die "error in ${EBUILD}"
	for v in DEPENDENCIES MYOPTIONS; do
		REPLY=__exh_all_${v}
		declare -g "${v}=${!REPLY} ${!v}"
		unset -v "${REPLY}"
	done
	DESCRIPTION=${DESCRIPTION-}
	SLOT=${SLOT:-0}
}
__exh_metadata() { # NAME and value, each ended by a zero byte
	local v
	declare -F src_fetch_extra >/dev/null && printf 'FETCH_EXTRA\0yes\0'
	for v in SUMMARY HOMEPAGE DOWNLOADS LICENCES SLOT PLATFORMS MYOPTIONS DEPENDENCIES RESTRICT INHERITED DEFINED_PHASES \
			UPSTREAM_CHANGELOG UPSTREAM_DOCUMENTATION UPSTREAM_RELEASE_NOTES; do
		[[ ${!v} ]] && printf '%s\0%s\0' "${v}" "${!v}"
	done
	printf 'END\0\0'
}

# ---- around the phases ---------------------------------------------------------------
__exh_before_unpack() {
	declare -F src_fetch_extra >/dev/null || return 0
	local EBUILD_PHASE_FUNC=src_fetch_extra
	EXHERES_PHASE=fetch_extra
	addwrite "${PORTAGE_ACTUAL_DISTDIR}"
	src_fetch_extra
	EXHERES_PHASE=unpack
}
__exh_after_install() {
	[[ ${__RP_LAYOUT} == cross ]] && return
	local from=${IMAGE}usr/${CHOST} d f to lib=$(__exh_libdir)
	__exh_libraries
	[[ -d ${from} ]] || return 0
	for d in "${from}"/*; do
		f=${d##*/}
		case ${f} in
			lib) # what Gentoo keeps in /usr/lib goes there
				for f in "${d}"/@(systemd|tmpfiles.d|sysusers.d|udev|modules-load.d|modules|firmware|python*|modprobe.d|sysctl.d|binfmt.d|environment.d|ocf|dracut|kernel); do
					[[ -e ${f} ]] && __exh_move "${f}" "${IMAGE}usr/lib/${f##*/}"
				done
				__exh_move "${d}" "${IMAGE}usr/${lib}" ;;
			bin|sbin|include|libexec|share) __exh_move "${d}" "${IMAGE}usr/${f}" ;;
		esac
	done
	find "${from}" -depth -type d -empty -delete
	return 0
}
# At home every library is in lib, so many build systems are left to put them there; here 64-bit ones belong in lib64.
__exh_libraries() {
	local lib=$(__exh_libdir) l=${IMAGE}usr/lib f names=()
	[[ ${lib} == lib || ! -d ${l} || -L ${l} ]] && return
	for f in "${l}"/*.@(so|so.*|a|la) "${l}"/@(pkgconfig|cmake|girepository-1.0); do
		[[ -e ${f} || -L ${f} ]] || continue
		names+=( "${f##*/}" )
		__exh_move "${f}" "${IMAGE}usr/${lib}/${f##*/}"
	done
	[[ ${names[*]} ]] || return 0
	while IFS= read -r -d '' f; do
		sed -i -E -e "s,(/usr|\\$\{(exec_)?prefix\}|\\$\{_IMPORT_PREFIX\}|\\$\{PACKAGE_PREFIX_DIR\})/lib(/|\"|'|;|\$| ),\\1/${lib}\\3,g" "${f}" || die "cannot change ${f}"
	done < <(find "${IMAGE}usr/${lib}/pkgconfig" "${IMAGE}usr/${lib}/cmake" "${IMAGE}usr/${lib}" -maxdepth 3 -type f \( -name '*.pc' -o -name '*.cmake' -o -name '*.la' \) -print0 2>/dev/null)
	einfo "moved from /usr/lib to /usr/${lib}: ${names[*]}"
}
__exh_move() { # a directory or file into a place that may exist already
	if [[ -d $1 && ! -L $1 ]]; then
		mkdir -p "$2" && cp -a --remove-destination "$1/." "$2/" && rm -rf "$1" || die "cannot move $1"
	else
		mkdir -p "${2%/*}" && mv "$1" "$2" || die "cannot move $1"
	fi
}

# ---- eclectic, as far as recipes use it --------------------------------------
# Several packages may provide the same file. Each keeps links for its own below /etc/env.d/alternatives/NAME/PROVIDER,
# and the file itself is a link into the provider in use, NAME/_current.
eclectic() {
	if [[ $1 != alternatives ]]; then
		ewarn "eclectic $*: there is no eclectic here, this was left out"
		return 0
	fi
	local action=$2 alt=$3 top=${ROOT%/}/etc/env.d/alternatives best= ignore= wanted= use= now= p l to i v; shift 3
	for p; do
		case ${p} in
			--best) best=1 ;;
			--ignore) ignore=1 ;;
			*) wanted=${p} ;;
		esac
	done
	local dir=${top}/${alt} list=${top}/${alt}/_current_list
	[[ -L ${dir}/_current ]] && now=$(readlink "${dir}/_current")
	__exh_provider() { [[ $1 && $1 != _* && -d ${dir}/$1 && ! ( ${ignore} && $1 == "${wanted}" ) ]]; }
	case ${action} in
		set) __exh_provider "${wanted}" || { eerror "${alt} has no provider ${wanted}"; return 1; }; use=${wanted} ;;
		unset) ;;
		update)
			if [[ ! ${best} ]]; then
				if __exh_provider "${now}"; then use=${now}
				elif __exh_provider "${wanted}"; then use=${wanted}; fi
			fi
			[[ ${use} ]] || use=$(for p in "${dir}"/*/; do
				p=${p%/}; p=${p##*/}; __exh_provider "${p}" || continue
				i=0; [[ -f ${dir}/${p}/_importance ]] && i=$(<"${dir}/${p}/_importance"); echo "${i} ${p}"
			done | sort -k1,1V -k2,2V | tail -n1 | cut -d' ' -f2-) ;;
		*) eerror "eclectic alternatives ${action} is not known here"; return 1 ;;
	esac
	unset -f __exh_provider
	local -A keep=(); local r=0
	if [[ ${use} ]]; then
		ln -snf "${use}" "${dir}/_current" || return 1
		while IFS= read -r l; do
			to=${ROOT%/}${l}
			if [[ -L ${to} && $(readlink "${to}") == *etc/env.d/alternatives/* || ! -e ${to} && ! -L ${to} ]]; then
				v=${l%/*}; p=
				while [[ ${v} ]]; do p+=../; v=${v%/*}; done
				mkdir -p "${to%/*}" && ln -snf "${p}etc/env.d/alternatives/${alt}/_current${l}" "${to}" && keep[${l}]=1 || r=1
			else
				eerror "${to} is there already and belongs to something else"; r=1
			fi
		done < <(cd "${dir}/${use}" && find . \( -type l -o -type f \) ! -path ./_importance | sed 's,^\.,,')
	fi
	if [[ -f ${list} ]]; then
		while IFS= read -r l; do
			to=${ROOT%/}${l}
			[[ ${l} && ! ${keep[${l}]} && -L ${to} && $(readlink "${to}") == *etc/env.d/alternatives/${alt}/* ]] && rm -f "${to}"
		done < "${list}"
	fi
	if [[ ! ${use} ]]; then
		rm -f "${dir}/_current" "${list}"; rmdir "${dir}" 2>/dev/null
		return 2
	fi
	printf '%s\n' "${!keep[@]}" | LC_ALL=C sort > "${list}"
	return ${r}
}
