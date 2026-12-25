#!/bin/bash
# Inside the container: this program builds the test set; tests/compare-installed.py looks at the result.
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
cp /src/build/alm /tmp/alm
mapfile -t set < /src/tests/build-set
/tmp/alm -1 --nodeps --jobs 3 --keep-going --color n "$@" "${set[@]/#/=}" > /work/mine.log 2>&1
echo "alm exit $?"
python3 -I /src/tests/snapshot.py /work/mine.json "${set[@]}"
tar -C / -cf /work/mine-env.tar $(printf 'var/db/pkg/%s/environment.bz2 ' "${set[@]}") 2>/dev/null
mkdir -p /work/logs; rm -f /work/logs/*; for d in /work/tmp/portage/*/*/; do [[ -f $d/temp/build.log ]] && cp "$d/temp/build.log" "/work/logs/$(basename "$d").log"; done
