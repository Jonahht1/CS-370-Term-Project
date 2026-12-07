#!/bin/bash
# J3 live check: disk_free in the health report and the low-disk warning,
# real hub and real sensord workers. -F 1048576 (1 TB) forces the warning.
set -u
OUT=/root/j3-live; mkdir -p "$OUT"; rm -f "$OUT"/disk.log
cd /root/CS-370-Term-Project/src/hub
echo "== 5. -R 1 -F 1048576, 3.5 s"
./hub -w ../sensord/sensord -l "$OUT/disk.log" -R 1 -F 1048576 & H=$!
sleep 3.5; kill -TERM $H; wait $H; echo "exit=$?"
df -m --output=avail "$OUT" | tail -1 | sed 's/^ */df avail MiB: /'
grep -E "hub start|health hub|low-disk" "$OUT/disk.log" | sed -E 's/^[0-9-]+ //; s/\[mono [0-9.]+\] //' | cut -c1-200
echo "health hub=$(grep -c '] health hub ' "$OUT/disk.log") low-disk=$(grep -c '] low-disk ' "$OUT/disk.log")"
pgrep -a "hub|sensord" || echo "nothing left running"
