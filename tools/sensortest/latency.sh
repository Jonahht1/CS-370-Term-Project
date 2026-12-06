#!/bin/bash
# latency.sh - C3 detection-latency runs on live beam_lo (run on the Pi).
#
#   ./latency.sh pilot             edge then polling, idle, 15 s each
#   ./latency.sh measure 'LOAD'    the four 60 s runs. LOAD is the shell
#                                  command that makes the CPU load; it is
#                                  run in the background and killed after.
# Block and clear the lower beam by hand, at an uneven pace, during each run.
set -eu
cd "$(dirname "$0")"

usage() { sed -n '4,7s/^# \{0,1\}//p' "$0" >&2; exit 2; }

case "${1:-}" in
pilot)   [ $# -eq 1 ] || usage; secs=15; load= ;;
measure) [ $# -eq 2 ] && [ -n "$2" ] || usage; secs=60; load=$2 ;;
*)       usage ;;
esac

make -s sensortest
dir=../../evidence/c3-latency-$(date +%Y%m%d-%H%M%S)-$1
mkdir "$dir"
{
	echo "date: $(date -Is)"
	echo "commit: $(git rev-parse HEAD)"
	echo "uncommitted: $(git status --porcelain -- . | tr '\n' ';')"
	echo "sensortest sha256: $(sha256sum sensortest | cut -d' ' -f1)"
	echo "kernel: $(uname -r), $(nproc) CPUs"
	echo "cpu governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor)"
	echo "seconds per run: $secs"
	echo "load command: ${load:-none}"
} >"$dir/conditions.txt"

load_pid=
stop_load() {
	if [ -n "$load_pid" ]; then
		kill -- "-$load_pid" 2>/dev/null || true # the whole group
		wait "$load_pid" 2>/dev/null || true
		load_pid=
	fi
}
trap stop_load EXIT
trap 'exit 130' INT TERM

run() { # run <name> [sensortest options...]
	name=$1
	shift
	echo
	echo "== $name: starts in 5 s, lasts $secs s =="
	sleep 5
	echo ">>> GO: block and clear the LOWER beam until this says stop"
	# --foreground so Ctrl+C reaches sensortest too
	timeout --foreground --preserve-status -s INT "$secs" \
		./sensortest -t "$@" "$dir/$name.csv" | tee "$dir/$name.console"
	echo "<<< stop"
}
set -o pipefail

run edge-idle
run poll-idle -p -i 10
if [ -n "$load" ]; then
	setsid bash -c "$load" >/dev/null 2>&1 &
	load_pid=$!
	sleep 2
	kill -0 -- "-$load_pid" 2>/dev/null ||
		{ echo "load command exited early: $load" >&2; exit 1; }
	uptime >"$dir/load-start.txt"
	run edge-loaded
	run poll-loaded -p -i 10
	kill -0 -- "-$load_pid" 2>/dev/null ||
		{ echo "load stopped before the runs ended" >&2; exit 1; }
	uptime >"$dir/load-end.txt"
fi
echo
echo "saved in $(realpath "$dir")"
