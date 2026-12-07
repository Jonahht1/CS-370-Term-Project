#!/bin/bash
# J3 live checks on the Pi: real hub, real sensord workers, real GPIO.
# Run from src/hub. Output dir: /root/j3-live
set -u
OUT=/root/j3-live; rm -rf "$OUT"; mkdir -p "$OUT"
cd /root/CS-370-Term-Project/src/hub
make -s -C ../sensord sensord GPIOD_LIBS=-lgpiod >/dev/null
echo "== 1. missing worker program (-w ./no-such-worker), 3 s"
./hub -w ./no-such-worker -l "$OUT/missing.log" 2>"$OUT/missing.stderr" & H=$!
sleep 3; kill -TERM $H; wait $H; echo "exit=$?"
echo "-- stderr:"; cat "$OUT/missing.stderr"
echo "-- log:"; grep -E "exec-failed|status=127" "$OUT/missing.log" | head -4
echo "== 2. GPIO22 held busy by gpiomon, 4 s"
gpiomon -c gpiochip0 22 >/dev/null & G=$!; sleep 0.5
./hub -w ../sensord/sensord -l "$OUT/busy.log" 2>"$OUT/busy.stderr" & H=$!
sleep 4; kill -TERM $H; wait $H; echo "exit=$?"; kill $G; wait $G 2>/dev/null
grep "worker-error" "$OUT/busy.log" | head -3
echo "== 3. bad -P values"
for v in 0 1501 abc ""; do ./hub -w ../sensord/sensord -l "$OUT/badp.log" -P "$v"; echo "-P '$v' exit=$?"; done
ls "$OUT/badp.log" 2>/dev/null || echo "no log created"
echo "== 4. rotation with real workers: -S 2 -R 1, 12 s"
./hub -w ../sensord/sensord -l "$OUT/rot.log" -S 2 -R 1 2>"$OUT/rot.stderr" & H=$!
sleep 12; kill -TERM $H; wait $H; echo "exit=$?"
ls -l "$OUT"/rot.log*
for f in $(ls "$OUT"/rot.log.* | sort -t. -k3 -n) "$OUT/rot.log"; do head -c 140 "$f" | head -1; done
cat $(ls "$OUT"/rot.log.* | sort -t. -k3 -n) "$OUT/rot.log" > "$OUT/rot-all.txt"
echo "lines=$(wc -l < "$OUT/rot-all.txt") unique=$(sort -u "$OUT/rot-all.txt" | wc -l)"
awk '{m=$4; sub(/\]/,"",m); if (m+0 < last+0) b++; last=m} END {print "backwards=" b+0}' "$OUT/rot-all.txt"
echo "health hub=$(grep -c '] health hub ' "$OUT/rot-all.txt") sensor=$(grep -cE '] health (beam_lo|beam_hi|door) ' "$OUT/rot-all.txt")"
tail -1 "$OUT/rot-all.txt"
pgrep -a "hub|sensord|gpiomon" || echo "nothing left running"
