#!/bin/bash
# Runs a command in a throw-away Gentoo container: no network, no root on the host, and everything
# it writes is gone afterwards except what it puts in /work.
#   container/run.sh [-w WORKDIR] COMMAND...
# ALM_NET=1 gives it a network (ports of the host's loopback stay out of reach); what it downloads
# is kept in WORKDIR/distfiles. ALM_NAME names the container, ALM_SHARES is its weight for the processor.
# The memory it gets is the limit, swap included, and when the whole computer runs out, it is the first to go.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
root=${ALM_ROOT:-$HOME/.cache/resolver-p-work/gentoo}
host=${ALM_HOST:-/mnt/gentoo}
work=${ALM_WORK:-$HOME/.cache/resolver-p-work/work}
if [[ ${1-} == -w ]]; then work=$2; shift 2; fi
mkdir -p "$work" "$work/tmp"
net=(--network none)
[[ ${ALM_NET-} ]] && { net=(--network pasta -e ALM_NET=1); mkdir -p "$work/distfiles"; }
[[ ${ALM_NAME-} ]] && net+=(--name "$ALM_NAME")
# ALM_REPOS=DIR: the repositories come from there and not from a Gentoo on this computer, which then need not exist.
lent=(-v "$host/var/db/repos:/var/db/repos:ro" -v "$host/var/cache/distfiles:/ro-distfiles:ro")
[[ ${ALM_REPOS-} ]] && lent=(-v "$ALM_REPOS:/var/db/repos")
[[ ${ALM_SHARES-} ]] && net+=(--cpu-shares "$ALM_SHARES")
tty=(); [[ -t 0 && -t 1 ]] && tty=(-it)
exec podman run --rm --init "${tty[@]}" "${net[@]}" --cap-add all --pids-limit 8192 \
    --security-opt seccomp=unconfined --security-opt label=disable --security-opt unmask=ALL \
    --cpus "${ALM_CPUS:-12}" --memory "${ALM_MEMORY:-10g}" --memory-swap "${ALM_MEMORY:-10g}" --oom-score-adj 1000 --tmpfs /run --tmpfs /dev/shm \
    "${lent[@]}" -v "$here:/src:ro" -v "$work:/work" -e PORTAGE_RO_DISTDIRS=/ro-distfiles -e LC_ALL=C.UTF-8 -e PLAN="${PLAN-}" -e ALM_BUILD="${ALM_BUILD-}" -e ALM_JOBS="${ALM_JOBS:-6}" \
    --rootfs "$root:O" /bin/bash /src/container/init.sh "$@"
