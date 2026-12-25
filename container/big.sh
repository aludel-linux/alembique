#!/bin/bash
# Inside the container: builds one package that is installed already, and compares the new files and records
# with those of the installed one, which the real emerge once built. The result stays as a binary package in WORKDIR/pkg.   big.sh =CATEGORY/PACKAGE-VERSION
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
cp "$([[ -x /work/alm ]] && echo /work/alm || echo /src/build/alm)" /tmp/alm; export NOCOLOR=1; p=${1#=}; o=/work/${p##*/}; mkdir -p "$o"
[[ -d /var/db/pkg/$p ]] && python3 -I /src/tests/snapshot.py "$o/before.json" "$p" > /dev/null
s=$SECONDS; PKGDIR=/work/pkg /tmp/alm -1 --nodeps --buildpkg "=$p" > "$o/out.txt" 2>&1; r=$?
echo "$p exit $r $(( (SECONDS - s) / 60 )) min" | tee "$o/result.txt"
cp /work/tmp/portage/$p/temp/build.log "$o/build.log" 2>/dev/null
[[ $r == 0 ]] && python3 -I /src/tests/snapshot.py "$o/after.json" "$p" > /dev/null
rm -rf "/work/tmp/portage/${p:?}"
exit $r
