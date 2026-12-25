#!/bin/bash
# On the host: builds packages one after another in the container, but only while the rest of the computer
# leaves the processor alone. Others at work for a while: the container is paused until they are done.
#   container/when-idle.sh WORKDIR PACKAGE...
# Memory: it starts only when ALM_MEMORY and 3 GB more are free, and is stopped at once when less than 3 GB are left for
# all; later it starts again (what it built by then is there, if the script keeps it).
# ALM_SCRIPT is another script than big.sh; then each argument is a line of arguments for it.
here=$(cd "$(dirname "$0")" && pwd) work=$1 name=alm-big; shift
cores=$(nproc) hz=$(getconf CLK_TCK)
log() { echo "$(date +%T) $*" | tee -a "$work/queue.log"; }
cgroup() { local p; p=$(podman inspect "$name" --format '{{.State.Pid}}' 2>/dev/null) && [[ ${p:-0} != 0 ]] && sed 's/^0:://; s#/container$##' "/proc/$p/cgroup" 2>/dev/null; }
busy() { awk '/^cpu /{print $2 + $3 + $4 + $7 + $8}' /proc/stat; }
mine() { local c; c=$(cgroup); [[ $c ]] || { echo 0; return; }; awk '/^usage_usec/{print $2}' "/sys/fs/cgroup$c/cpu.stat" 2>/dev/null || echo 0; }
others() { # percent of the whole processor used by everything else, over 5 seconds
	local a b m n; a=$(busy) m=$(mine); sleep 5; b=$(busy) n=$(mine)
	[[ $m == 0 || $n == 0 ]] && m=0 n=0
	echo $(( ((b - a) * 100 / hz - (n - m) / 10000) / 5 / cores ))
}
quiet() { local ok=0; while (( ok < $1 )); do (( $(others) < 20 )) && ok=$((ok + 1)) || ok=0; done; }
free() { awk '/^MemAvailable/{print int($2 / 1024)}' /proc/meminfo; } # MB
limit=${ALM_MEMORY:-10g}; limit=$(( ${limit%g} * 1024 ))
guard() { # every second, for as long as the process $1 lives
	while kill -0 "$1" 2>/dev/null; do
		if (( $(free) < 3072 )); then
			: > "$work/no-memory"; log "stopped, only $(free) MB of memory left"
			podman rm -f -t 0 "$name" >/dev/null 2>&1
		fi
		sleep 1
	done
}
trap 'podman unpause $name >/dev/null 2>&1; podman stop -t 5 $name >/dev/null 2>&1; exit 1' INT TERM
for p; do for (( try = 1; try <= 20; try++ )); do
	rm -f "$work/no-memory"
	(( $(free) >= limit + 3072 )) || log "waiting for $((limit + 3072)) MB of free memory, there are $(free)"
	until (( $(free) >= limit + 3072 )); do sleep 15; done
	log "waiting for a quiet minute before $p"; quiet 12
	(( $(free) >= limit + 3072 )) || continue
	log "building $p"
	ALM_NET=1 ALM_NAME=$name ALM_CPUS=${ALM_CPUS:-12} ALM_JOBS=${ALM_JOBS:-8} ALM_MEMORY=${ALM_MEMORY:-10g} ALM_SHARES=64 \
		nice -n 19 "$here/run.sh" -w "$work" "${ALM_SCRIPT:-/src/container/big.sh}" $p > "$work/run.txt" 2>&1 & child=$!
	guard $child &
	hot=0
	while kill -0 $child 2>/dev/null; do
		(( $(others) > 40 )) && hot=$((hot + 1)) || hot=0
		if (( hot >= 4 )); then
			podman pause $name >/dev/null 2>&1 && log "paused, others need the processor"
			quiet 12; podman unpause $name >/dev/null 2>&1 && log "goes on"; hot=0
		fi
	done
	wait $child; log "$(grep ' exit ' "$work/run.txt" || echo "$p ended without a result, see $work/run.txt")"
	[[ -e $work/no-memory ]] || break
	sleep 60
done; done
log "done"
