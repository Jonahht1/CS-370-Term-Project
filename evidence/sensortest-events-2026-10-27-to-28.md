# Historical sensortest log, 2026-10-27 to 2026-10-28

**Live sensor data, not replayed or synthetic. Kept for its history only.**
`sensortest-events-2026-10-27-to-28.log` is the `tools/sensortest/events.log`
that Cole's early bench runs wrote on the Raspberry Pi 5. The sensors were
wired on the breadboard and not mounted in a doorway, and the hand movements
were unscripted. The log is **not** classification evidence, because no
classifier existed and no trials were labeled. It is also **not**
performance evidence, because nothing measured latency, CPU use, accuracy, or
debounce behavior.

The file is an unchanged, byte-for-byte copy of the local `events.log`, which
is still gitignored. We copied it on 2026-12-03 so it would not exist only on
one Pi:

```
17ad4b3676478dc201fae93f498f136f058aaa526240030286c2e770a613b03c  sensortest-events-2026-10-27-to-28.log
```

## What it holds

The log has three start/stop sessions, recorded by the edge-event-only
sensortest from commit `b68d25e`. That version had no polling mode, so the log
has no `mode` lines. It ran with kernel edge timestamps, no debounce on the
beams, and 50 ms kernel debounce on the door.

| Session | Wall-clock time | Activity |
|---|---|---|
| 1 | 2026-10-27 10:56:51 – 10:57:09 | 4 door edges |
| 2 | 2026-10-27 10:58:26 – 10:59:02 | 8 `beam_hi` edges, then 6 `beam_lo` edges |
| 3 | 2026-10-28 13:03:26 – 13:04:46 | 2 `beam_hi` and 4 `beam_lo` edges, then 20 door edges |

- Sessions 1 and 2 (the first 28 lines) are the same lines already committed
  in `m3-sensor-events.log`. Session 3 (the last 31 lines) was not in any
  evidence file until now.
- Every session starts with both beams reading `blocked`. We recorded this
  as-is and did not investigate it, as in the 2026-11-15 bench tests.
- The `[mono]` values are kernel CLOCK_MONOTONIC timestamps. Edge lines use
  the kernel's edge time. `initial` lines use the time the level was read.
  The leading wall-clock time is when the line was written.
