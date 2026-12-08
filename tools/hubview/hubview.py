#!/usr/bin/env python3
"""hubview.py - follow a hub log and print it as readable, colored events.

  python3 hubview.py <hub.log>     replay the log from the start, then follow it

Display only: it reads the log and changes nothing (interface layer; no
graded mechanism lives here). Sensor names, worker failures and
restarts, recovery time (from the hub's monotonic time, from the
failure line to the new worker's first reading), episodes, and one
status line per health report, printed only when it changes or once a
minute. Ctrl+C to stop. Use tools/hubview/demo.sh to start the hub too.
"""
import re
import sys
import time

NAMES = {"beam_lo": "lower beam", "beam_hi": "upper beam", "door": "door", "hub": "hub"}
REASONS = {
    "exited": "process died",
    "stall": "stopped responding",
    "fatal-error": "reported a fatal error",
    "protocol": "sent a bad message",
    "timing": "sent a reading too late",
    "overflow": "fell behind (queue full)",
    "startup-timeout": "never finished starting",
}
SIGNALS = {"9": "SIGKILL", "15": "SIGTERM", "2": "SIGINT", "11": "SIGSEGV", "6": "SIGABRT"}

RED, YEL, GRN, CYA, MAG, DIM, BOLD, OFF = (
    "\033[1;31m", "\033[1;33m", "\033[1;32m", "\033[36m", "\033[1;35m",
    "\033[2m", "\033[1m", "\033[0m")

LINE = re.compile(r"^\S+ (\d\d:\d\d:\d\d)\.\d+ \[mono ([\d.]+)\] (.*)$")
KV = re.compile(r"(\w+)=(\S+)")

failed_at = {}   # sensor -> mono time of its failure
health = {}      # sensor -> short status, from the latest report
last_status = ["", 0.0]  # what was printed, and when (mono)


def out(t, who, text, color=""):
    name = NAMES.get(who, who)
    print(f"{DIM}{t}{OFF}  {BOLD}{name:<11}{OFF} {color}{text}{OFF if color else ''}",
          flush=True)


def handle(raw):
    m = LINE.match(raw)
    if not m:
        return
    t, mono, msg = m.group(1), float(m.group(2)), m.group(3)
    words = msg.split()
    kind = words[0]
    kv = dict(KV.findall(msg))

    if kind == "hub" and words[1] == "start":
        out(t, "hub", f"started (pid {kv['pid']}), health report every {kv.get('health', '?')}", GRN)
    elif kind == "hub" and words[1] == "stopping":
        out(t, "hub", "stopping: asking every worker to stop", YEL)
    elif kind == "hub" and words[1] == "stop:":
        out(t, "hub", f"stopped cleanly: {kv['episodes']} episodes, {kv['restarts']} restarts", GRN)
    elif kind == "worker-started":
        if kv["gen"] == "1":
            out(t, words[1], f"worker running (pid {kv['pid']})")
    elif kind == "restarted":
        gen = kv["gen"].split("->")[1]
        out(t, words[1], f"\u21bb new worker #{gen} started (pid {kv['pid']})", YEL)
    elif kind == "reading":
        s, state = words[1], words[5]
        if words[4] == "initial":
            if words[1] in failed_at:
                dt = mono - failed_at.pop(words[1])
                out(t, s, f"\u2714 RECOVERED: reads {state}, {dt:.2f} s after the failure", GRN)
            else:
                out(t, s, f"first reading: {state}")
        elif words[4] == "resync":
            out(t, s, "state unknown (edges were lost)", YEL)
        else:
            out(t, s, state, MAG if state in ("blocked", "open") else "")
    elif kind == "worker-failed":
        s = words[1]
        failed_at.setdefault(s, mono)
        why = REASONS.get(kv.get("reason"), kv.get("reason"))
        out(t, s, f"\u2716 WORKER FAILED: {why}", RED)
    elif kind == "worker-stopped":
        out(t, words[1], "worker stopped (shutdown)", DIM)
    elif kind == "worker-exit":
        sig = kv.get("signal")
        if sig:
            out(t, words[1], f"  old process gone (killed by {SIGNALS.get(sig, 'signal ' + sig)})", RED)
        elif kv.get("status") not in (None, "0"):
            out(t, words[1], f"  old process exited with status {kv['status']}", RED)
    elif kind == "unavailable":
        if words[1] in failed_at:
            out(t, words[1], "  sensor is now UNKNOWN: classification goes on with the others", RED)
    elif kind == "restart-scheduled":
        ms = int(kv["backoff"].rstrip("ms"))
        out(t, words[1], f"  restarting in {ms / 1000:g} s", YEL)
    elif kind == "worker-error":
        meaning = msg.split(": ", 1)[1] if ": " in msg else msg
        out(t, words[1], f"error: {meaning}", YEL)
    elif kind == "episode":
        label = words[2].upper()
        tags = " (DEGRADED)" if "DEGRADED" in msg else ""
        tags += " (timed out)" if "TIMED-OUT" in msg else ""
        color = GRN if label in ("HUMAN-SIZED", "PET-SIZED") else YEL
        out(t, "hub", f"EPISODE #{words[1][1:]}: {label}, door {kv.get('door')}{tags}", color)
    elif kind == "health":
        who = words[1]
        if who == "hub":
            health.clear()
            health["hub"] = (f"up {kv['uptime']}, {kv['workers_up']} workers up, "
                             f"{kv['restarts_total']} restart{'' if kv['restarts_total'] == '1' else 's'}, "
                             f"{kv['episodes']} episode{'' if kv['episodes'] == '1' else 's'}, "
                             f"memory {int(kv['rss'].rstrip('kB')) / 1000:.1f} MB")
        else:
            st = words[2]
            extra = f", worker #{kv['gen']}" if kv["gen"] != "1" else ""
            health[who] = (f"{NAMES[who]} {'up' if st == 'up' else 'DOWN'}{extra}")
            if who == "door":
                sensors = " | ".join(health[s] for s in ("beam_lo", "beam_hi", "door") if s in health)
                line = f"{health.get('hub', '')}  [{sensors}]"
                same = re.sub(r"^up \S+, ", "", line) == last_status[0]
                if not same or mono - last_status[1] >= 60:
                    out(t, "status", line, CYA)
                    last_status[:] = [re.sub(r"^up \S+, ", "", line), mono]
    elif kind.startswith("log-continued") or kind == "low-disk":
        out(t, "hub", msg, YEL)


def follow(path):
    with open(path, errors="replace") as f:
        while True:
            line = f.readline()
            if line:
                handle(line.rstrip("\n"))
            else:
                time.sleep(0.1)


if __name__ == "__main__":
    print(f"{RED}red{OFF} = failure   {YEL}yellow{OFF} = recovery in progress   "
          f"{GRN}green{OFF} = recovered / classified   {CYA}cyan{OFF} = health status\n")
    try:
        follow(sys.argv[1] if len(sys.argv) > 1 else "hub.log")
    except KeyboardInterrupt:
        print()
