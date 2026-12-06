#!/bin/bash
# J1 stress checks on the Pi with the REAL hub and (parts 1 and 3) the
# REAL sensord workers. Logs go to /root/j1-stress/. Takes about 6 minutes.
#   part 1  GPIO22 held busy by gpiomon: beam_hi fails repeatedly, delays
#           grow, then the line is released and beam_hi recovers
#   part 2  a worker that closes its socket but keeps running: the hub must
#           SIGKILL it 3 s after the failure (REAP_NS path)
#   part 3  every worker killed as soon as it starts, for 150 s: growth to
#           the 30 s cap, then fd/zombie/RSS leak check, then the 60 s reset
set -u
HUBDIR=/root/CS-370-Term-Project/src/hub
OUT=/root/j1-stress
W=../sensord/sensord
mkdir -p $OUT && rm -f $OUT/*.log
cd $HUBDIR || exit 1

nfd()  { ls /proc/$1/fd 2>/dev/null | wc -l; }
rss()  { awk '/VmRSS/{print $2" kB"}' /proc/$1/status 2>/dev/null; }
zomb() { ps -o stat= --ppid $1 | grep -c Z; }
kids() { ps -o pid= --ppid $1 | wc -l; }
stop_hub() {
	kill -TERM $1
	for i in $(seq 50); do kill -0 $1 2>/dev/null || break; sleep 0.1; done
	wait $1; echo "hub exit status: $?"
}

for l in 17 22 27; do
	gpioinfo -c gpiochip0 $l | grep -q '"sensord\|consumer=' && \
		echo "WARNING: line $l looks in use"
done

echo "=== PART 1: GPIO22 busy, then released ==="
gpiomon -c gpiochip0 22 >/dev/null 2>&1 & MON=$!
sleep 1
./hub -w $W -l $OUT/p1-busy.log </dev/null >/dev/null 2>&1 & HUB=$!
sleep 20
echo "releasing GPIO22 at $(date +%T)"
kill $MON; wait $MON 2>/dev/null
sleep 17
echo "beam_hi running: $(pgrep -f 'sensord -P [0-9]+ beam_hi' | wc -l)"
stop_hub $HUB

echo "=== PART 2: worker closes its socket but keeps running ==="
cat > $OUT/closer.sh <<'EOF'
#!/bin/sh
exec 3>&-
exec sleep 30
EOF
chmod 700 $OUT/closer.sh
./hub -w $OUT/closer.sh -l $OUT/p2-noexit.log </dev/null >/dev/null 2>&1 & HUB=$!
sleep 5
stop_hub $HUB
echo "leftover sleep 30 processes: $(pgrep -fc 'sleep 30')"

echo "=== PART 3: kill every worker as soon as it starts, 150 s ==="
./hub -w $W -l $OUT/p3-churn.log </dev/null >/dev/null 2>&1 & HUB=$!
sleep 3
echo "baseline: fds=$(nfd $HUB) children=$(kids $HUB) zombies=$(zomb $HUB) rss=$(rss $HUB)"
ls -l /proc/$HUB/fd | awk 'NR>1{print "  fd", $9, $NF}'
END=$((SECONDS + 150)); K=0
while [ $SECONDS -lt $END ]; do
	for p in $(pgrep -f 'sensord -P [0-9]+ (beam_lo|beam_hi|door) '); do
		kill -9 $p 2>/dev/null && K=$((K + 1))
	done
	sleep 0.25
done
echo "kills sent: $K; stopped killing at $(date +%T); waiting for recovery"
for i in $(seq 40); do
	[ "$(pgrep -fc 'sensord -P [0-9]+ (beam_lo|beam_hi|door) ')" = 3 ] && break
	sleep 1
done
sleep 3
echo "after churn: fds=$(nfd $HUB) children=$(kids $HUB) zombies=$(zomb $HUB) rss=$(rss $HUB) workers=$(pgrep -fc 'sensord -P [0-9]+ ')"
ls -l /proc/$HUB/fd | awk 'NR>1{print "  fd", $9, $NF}'
echo "waiting 65 s so the workers run past the 60 s reset ($(date +%T))"
sleep 65
P=$(pgrep -f 'sensord -P [0-9]+ beam_hi ')
echo "kill -9 beam_hi pid=$P at $(date +%T)"
kill -9 $P
sleep 2
grep "restart-scheduled beam_hi" $OUT/p3-churn.log | tail -1 | sed 's/.*\] //'
stop_hub $HUB
echo "=== done ==="
