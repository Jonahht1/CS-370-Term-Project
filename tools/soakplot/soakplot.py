#!/usr/bin/env python3
"""Draw memory and CPU graphs for the hub and its three workers from the
`health` lines of a hub log (J2 format). Interface layer only: reads a log,
writes two PNGs and one CSV. Needs matplotlib.

    python3 tools/soakplot/soakplot.py <hub.log> <out_dir>

Memory: VmRSS of each process at each report.
CPU: CPU time used between two reports divided by the wall time between them,
as a percent of one core. An interval in which a worker was replaced (pid
changed) or down is left out, because its counter restarted from zero.
Vertical lines mark worker restarts (`restarted` lines in the log).
"""
import csv
import re
import sys
from datetime import datetime

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

NAMES = ["hub", "beam_lo", "beam_hi", "door"]
LABELS = {"hub": "hub", "beam_lo": "lower beam", "beam_hi": "upper beam",
          "door": "door"}
COLORS = {"hub": "#257de0", "beam_lo": "#f47230", "beam_hi": "#00b894",
          "door": "#f2a600"}  # reference palette slots 1-4, fixed order
TEXT, TEXT2, GRID = "#191919", "#666666", "#e5e5e5"

LINE = re.compile(r"^(\S+ \S+) \[mono [0-9.]+\] (\S+) (\S+)(.*)$")


def stamp(s):
    return datetime.strptime(s, "%Y-%m-%d %H:%M:%S.%f")


def field(rest, key):
    m = re.search(r"\b" + key + r"=(\S+)", rest)
    return m.group(1) if m else None


def num(v, suffix):
    if v is None or not v.endswith(suffix) or v[:-len(suffix)] == "?":
        return None
    return int(v[:-len(suffix)])


def parse(path):
    start, rows, restarts, kills = None, [], [], []
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            m = LINE.match(line.rstrip("\n"))
            if not m:
                continue
            when, kind, who, rest = stamp(m.group(1)), m.group(2), m.group(3), m.group(4)
            if kind == "hub" and who == "start" and start is None:
                start = when
            if start is None:
                continue
            h = (when - start).total_seconds() / 3600
            if kind == "restarted":
                restarts.append((h, who))
            elif kind == "worker-failed" and "reason=exited" in rest:
                kills.append((h, who))
            elif kind == "health" and who in NAMES:
                up = who == "hub" or rest.lstrip().startswith("up")
                rows.append({
                    "hours": round(h, 4), "process": who, "up": int(up),
                    "pid": field(rest, "pid") if who != "hub" else "hub",
                    "rss_kB": num(field(rest, "rss"), "kB"),
                    "cpu_ms": num(field(rest, "cpu"), "ms"),
                })
    return rows, restarts, kills


def cpu_rates(rows, who):
    xs, ys, prev = [], [], None
    for r in rows:
        if r["process"] != who:
            continue
        if (prev and r["up"] and prev["up"] and r["pid"] == prev["pid"]
                and r["cpu_ms"] is not None and prev["cpu_ms"] is not None
                and r["hours"] > prev["hours"]):
            secs = (r["hours"] - prev["hours"]) * 3600
            xs.append(r["hours"])
            ys.append(100 * (r["cpu_ms"] - prev["cpu_ms"]) / 1000 / secs)
        prev = r
    return xs, ys


def style(ax, ylabel, end):
    ax.set_xlim(0, end)
    ax.set_xticks(range(0, int(end) + 1, 6))
    ax.set_xlabel("hours since start (2026-12-06 21:02)", color=TEXT2)
    ax.set_ylabel(ylabel, color=TEXT2)
    ax.grid(axis="y", color=GRID, linewidth=0.8)
    for s in ("top", "right"):
        ax.spines[s].set_visible(False)
    for s in ("left", "bottom"):
        ax.spines[s].set_color("#bbbbbb")
    ax.tick_params(colors=TEXT2)


def marks(ax, restarts, kills):
    for h, _ in restarts:
        ax.axvline(h, color="#cccccc", linewidth=0.8, zorder=0)
    for h, _ in kills:
        ax.axvline(h, color=TEXT2, linewidth=1.2, linestyle="--", zorder=0)


def legend(ax, where):
    lg = ax.legend(loc=where, ncol=4, fontsize=9, frameon=True,
                   facecolor="white", edgecolor="none", framealpha=1)
    lg.set_zorder(5)


def end_labels(ax, ends, lo, hi):
    """Direct labels at the right end, nudged apart so they don't overlap."""
    gap = (hi - lo) * 0.06
    placed = []
    for y, who in sorted(ends):
        y = max([y] + [p + gap for p in placed[-1:]])
        placed.append(y)
        ax.annotate(LABELS[who], (1.0, y), xycoords=("axes fraction", "data"),
                    xytext=(6, 0), textcoords="offset points",
                    va="center", color=TEXT, fontsize=9)


def main(log, out):
    rows, restarts, kills = parse(log)
    end = max(r["hours"] for r in rows)
    with open(f"{out}/soak-health.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)

    note = ("Live soak, mounted sensors. Gray lines: worker restarts; "
            "dashed: planned kill -9 of the upper-beam worker.")

    fig, ax = plt.subplots(figsize=(9, 4.2), dpi=150)
    ends = []
    for who in NAMES:
        pts = [(r["hours"], r["rss_kB"]) for r in rows
               if r["process"] == who and r["up"] and r["rss_kB"] is not None]
        ax.plot([p[0] for p in pts], [p[1] for p in pts], color=COLORS[who],
                linewidth=2, label=LABELS[who])
        ends.append((pts[-1][1], who))
    marks(ax, restarts, kills)
    lo, hi = 1400, 1700  # zoomed so the lines separate; stated in the note
    ax.set_ylim(lo, hi)
    style(ax, "resident memory (kB)", end)
    end_labels(ax, ends, lo, hi)
    legend(ax, "lower left")
    ax.set_title("Memory (RSS) of the hub and each worker, every 15 minutes",
                 loc="left", color=TEXT, fontsize=11)
    fig.text(0.01, 0.01, note + " The axis starts at 1400 kB.",
             color=TEXT2, fontsize=8)
    fig.tight_layout(rect=(0, 0.04, 1, 1))
    fig.savefig(f"{out}/soak-memory.png")

    fig, ax = plt.subplots(figsize=(9, 4.2), dpi=150)
    ends, top = [], 0
    for who in NAMES:
        xs, ys = cpu_rates(rows, who)
        ax.plot(xs, ys, color=COLORS[who], linewidth=2, label=LABELS[who])
        ends.append((ys[-1], who))
        top = max(top, max(ys))
    top = top * 1.3
    marks(ax, restarts, kills)
    ax.set_ylim(0, top)
    style(ax, "CPU, % of one core", end)
    end_labels(ax, ends, 0, top)
    legend(ax, "upper left")
    ax.set_title("CPU use of the hub and each worker, per 15-minute interval",
                 loc="left", color=TEXT, fontsize=11)
    fig.text(0.01, 0.01, note + " Intervals with a restart are left out.",
             color=TEXT2, fontsize=8)
    fig.tight_layout(rect=(0, 0.04, 1, 1))
    fig.savefig(f"{out}/soak-cpu.png")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: soakplot.py <hub.log> <out_dir>")
    main(sys.argv[1], sys.argv[2])
