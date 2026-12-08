#!/bin/bash
# demo.sh - start the monitor (unless a hub is already running) and show
# its log as readable events. Run from anywhere on the Pi:
#
#   tools/hubview/demo.sh [logfile]     default: src/hub/hub.log
#
# The hub runs in the background with health reports every 10 s, so it
# keeps running after this script stops. Ctrl+C stops the viewer only.
# Stop the hub with:  pkill -TERM -x hub
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
log=$(realpath -m "${1:-$root/src/hub/hub.log}")
cd "$root/src/hub" || exit 1
if [ ! -x ./hub ] || [ ! -x ../sensord/sensord ]; then
	echo "build first: make (in $root)" >&2
	exit 1
fi
if pgrep -x hub >/dev/null; then
	echo "a hub is already running; showing $log"
else
	setsid -f ./hub -w ../sensord/sensord -l "$log" -R 10 >/dev/null 2>&1
	sleep 0.5
fi
exec python3 "$root/tools/hubview/hubview.py" "$log"
