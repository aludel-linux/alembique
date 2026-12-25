#!/bin/bash
# Inside the container: builds the updates of the lent system as binary packages in WORKDIR/pkg. Nothing else is kept, so a
# run that was interrupted installs what is there already and goes on.   update.sh [build|resume|fetch|test] [ARGUMENTS OF alm instead of @world]
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
export NOCOLOR=1 PKGDIR=/work/pkg; mkdir -p "$PKGDIR"; cp /src/build/alm /tmp/alm
mode=build; case ${1-} in build|resume|fetch|test) mode=$1; shift ;; esac
what=("$@"); [[ $# -gt 0 ]] || what=(-uDN @world)
s=$SECONDS; o=(--with-bdeps=y --usepkg --buildpkg --keep-going)
plan() { grep -E '^\[(ebuild|binary)' | sed -E 's/^\[[^]]*\] ([^ :]+).*/\1/'; }
[[ $mode == test ]] || /tmp/alm -p "${o[@]}" "${what[@]}" 2>&1 | plan > /work/list.txt
# Three at once only with memory for that.
many=(--jobs 3 --load-average 14); (( $(cat /sys/fs/cgroup/memory.max 2>/dev/null || echo 0) >= 9 << 30 )) || many=()
case $mode in
fetch) /tmp/alm "${o[@]}" --fetchonly "${what[@]}" > /work/fetch.txt 2>&1; r=$? ;;
test) # what was built has to do for the real emerge, too: all of it, from the packages alone
	emerge --with-bdeps=n --usepkgonly --color=n --keep-going "${what[@]}" > /work/test.txt 2>&1; r=$? ;;
build)
	/tmp/alm "${o[@]}" "${many[@]}" "${what[@]}" > /work/build.txt 2>&1; r=$?
	# Several at once may have been too much for the memory; what is left gets it all.
	[[ $r == 0 ]] || { /tmp/alm "${o[@]}" "${what[@]}" > /work/again.txt 2>&1; r=$?; } ;;
resume) # one after another, each going on where it was stopped, be it by a restart or for want of memory. The first that
	# fails ends it: what comes later would be built with the old version of it.
	plan_now() { /tmp/alm -p "${o[@]}" "${what[@]}" 2>&1 | grep -E '^\[(ebuild|binary)' | sed -E 's/^\[(ebuild|binary)[^]]*\] ([^ :]+).*/\1 \2/'; }
	: > /work/resume.txt; plan_now > /work/todo.txt; r=0
	# What is ready goes in together, up to the next one to build: half of Qt alone fits nothing. The rest follows, so --abi=warn.
	ready=()
	put_in() {
		[[ ${#ready[@]} -gt 0 ]] || return 0
		/tmp/alm -1 --usepkgonly --nodeps --abi=warn "${ready[@]}" >> /work/resume.txt 2>&1 && echo "=== ${ready[*]#=} done" >> /work/resume.txt && ready=() && return 0
		echo "=== NOT INSTALLED, one of: ${ready[*]#=}" >> /work/resume.txt; return 1
	}
	# What an interrupted build has saved holds the number of jobs, too, and that would win.
	jobs() { export MAKEOPTS=-j$1; local f=/work/tmp/portage/$cpv/temp/environment; [[ ! -e $f ]] || sed -i -E "s/^(declare -x MAKEOPTS=).*/\\1\"-j$1\"/" "$f"; }
	exec 3< /work/todo.txt
	while read -r kind cpv <&3; do
		if [[ $kind == ebuild ]]; then
			put_in || { r=1; break; }
			cp=$(sed -E 's/-[0-9][^-]*(-r[0-9]+)?$//' <<< "$cpv"); e=/var/db/repos/gentoo/$cp/${cpv#*/}.ebuild
			# Without its configuration finished there is nothing worth going on with.
			[[ -e /work/tmp/portage/$cpv/.done-configure ]] || /tmp/alm ebuild "$e" clean >> /work/resume.txt 2>&1
			echo "=== $cpv: building" >> /work/resume.txt; jobs "${ALM_JOBS:-4}"
			/tmp/alm ebuild "$e" package >> /work/resume.txt 2>&1 || { echo "=== $cpv: once more, one job" >> /work/resume.txt; jobs 1
				/tmp/alm ebuild "$e" package >> /work/resume.txt 2>&1; } || { echo "=== $cpv FAILED" >> /work/resume.txt; r=1; break; }
			/tmp/alm ebuild "$e" clean >> /work/resume.txt 2>&1
		fi
		ready+=("=$cpv")
	done
	[[ $r != 0 ]] || put_in || r=1 ;;
esac
# Records and files of all of them, for tests/compare-installed.py: as alm left them, and as emerge installs them from the packages.
[[ $mode == fetch ]] || python3 -I /src/tests/snapshot.py "/work/${mode/resume/build}.json" $(cat /work/list.txt) > /dev/null
echo "$mode exit $r $(( (SECONDS - s) / 60 )) min"
exit $r
