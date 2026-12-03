#!/bin/sh
# hwtest.sh - ACTUAL hardware smoke test for sensord (run on the Pi).
#
# For each sensor in turn, starts the real worker (ASan build) through
# sensord-recv, then checks with gpioinfo that the worker requested ONLY
# its own line, with the expected bias, edges, debounce, and consumer.
# Then it stops the worker with SIGTERM and requires HELLO, an INITIAL
# reading, at least one PROGRESS, BYE, no protocol error, and a clean
# (leak-free) exit. Nobody needs to touch the sensors; the INITIAL state
# is whatever the sensor reads at that moment.
#
# Refuses to run if anything else holds GPIO17, 22, or 27.
set -u

fail=0
out=$(mktemp)

held() {
	gpioinfo -c gpiochip0 17 22 27 | grep 'consumer=' || true
}

if [ -n "$(held)" ]; then
	echo "FAIL sensor lines already in use; stop that program first:"
	held
	rm -f "$out"
	exit 1
fi

# expect <gpio> <text gpioinfo must show for that line>
expect() {
	if gpioinfo -c gpiochip0 "$1" | grep -qF "$2"; then
		echo "ok   GPIO$1: $2"
	else
		echo "FAIL GPIO$1: expected '$2'"
		gpioinfo -c gpiochip0 "$1"
		fail=1
	fi
}

# free <gpio>: no program holds the line
free() {
	if gpioinfo -c gpiochip0 "$1" | grep -q 'consumer='; then
		echo "FAIL GPIO$1 should not be requested"
		gpioinfo -c gpiochip0 "$1"
		fail=1
	else
		echo "ok   GPIO$1 not requested"
	fi
}

# has <count-at-least> <pattern> <description>
has() {
	if [ "$(grep -c -- "$2" "$out")" -ge "$1" ]; then
		echo "ok   $3"
	else
		echo "FAIL $3"
		fail=1
	fi
}

# run_one <sensor> <its gpio> <line settings text> <other gpio> <other gpio>
run_one() {
	echo "--- $1 ---"
	./sensord-recv -b ./sensord-asan "$1" >"$out" 2>&1 &
	pid=$!
	sleep 1.5
	expect "$2" "$3 consumer=\"sensord-$1\""
	free "$4"
	free "$5"
	kill -TERM "$pid"
	wait "$pid"
	status=$?
	has 1 " $1 gen=1 seq=0 HELLO pid=" "HELLO first"
	has 1 "READING INITIAL" "INITIAL reading: $(grep -o 'INITIAL *[a-z]*' "$out" | head -1)"
	has 1 " PROGRESS safe=" "PROGRESS while quiet"
	has 1 " BYE$" "BYE on SIGTERM"
	has 1 "worker exit status 0" "worker exited 0 (ASan clean)"
	if grep -q 'order: worker failed' "$out"; then
		echo "FAIL ordering module reported a failure"
		fail=1
	fi
	if [ "$status" -ne 0 ]; then
		echo "FAIL sensord-recv exit status $status"
		fail=1
	fi
	if [ "$fail" -ne 0 ]; then
		echo "--- output ---"
		cat "$out"
	fi
}

run_one beam_lo 17 'bias=disabled edges=both' 22 27
run_one beam_hi 22 'bias=disabled edges=both' 17 27
run_one door    27 'bias=pull-up edges=both debounce-period=50ms' 17 22

rm -f "$out"
[ "$fail" -eq 0 ] && echo "ACTUAL HARDWARE smoke test passed"
exit "$fail"
