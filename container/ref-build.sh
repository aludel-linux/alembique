#!/bin/bash
# Inside the container: the real emerge builds the test set; the result is the reference.
[[ -d /src/container ]] || { echo "${0##*/} changes the system it runs in: only with container/run.sh" >&2; exit 2; }
mapfile -t set < /src/tests/build-set
emerge -1 --nodeps --jobs 3 --keep-going --quiet-build y --color n "${set[@]/#/=}" > /work/ref.log 2>&1
echo "emerge exit $?"
python3 -I /src/tests/snapshot.py /work/ref.json "${set[@]}"
tar -C / -cf /work/ref-env.tar $(printf 'var/db/pkg/%s/environment.bz2 ' "${set[@]}") 2>/dev/null
