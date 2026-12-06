# Hub live session with J1 restart, 2026-12-06

**Live, hand-operated session with the real sensors. No replayed,
synthetic, or simulated data.** Jonah ran the hub from commit 4d88335
(branch `j1-worker-restart`) on his Raspberry Pi 5 (DietPi, Debian 13,
kernel 6.18.50+rpt-rpi-2712, gcc 14.2.0, libgpiod 2.2.1) for about 27
minutes, 17:41:12 to 18:08:21, while aligning the beams by hand and
trying lower-only, both-beam, and door actions. Sensors were held by hand
on the bench, **not mounted in a doorway**. The classifier thresholds are
the uncalibrated defaults. This is integration and J1 evidence, **not** an
accuracy trial: the actions were unscripted and not labeled.

The log is an unchanged byte-for-byte copy of what the hub wrote (run in
`src/hub/` as `./hub -w ../sensord/sensord -l live.log`):

```
154380458c724dd6eae1339614fe1f8db468d29193be4e060b0e76f8e1598edf  hub-j1-live-session-2026-12-06.log  (from live.log)
```

## J1: live kill -9 of the upper-beam worker

| Time | Line | Meaning |
|---|---|---|
| 18:07:27.869 | (shell) `kill -9 2925` | beam_hi gen 1 killed |
| 18:07:27.870 | `worker-failed beam_hi gen=1 reason=exited` | detected after 1 ms |
| 18:07:27.870 | `unavailable beam_hi gen=1` | classifier sees beam_hi as unknown |
| 18:07:27.974 | `worker-exit beam_hi gen=1 pid=2925 signal=9` | old worker reaped |
| 18:07:27.979 | `restart-scheduled beam_hi after gen=1 backoff=500ms` | first delay |
| 18:07:28.495 | `worker-started beam_hi gen=2 pid=3022` / `restarted ... restarts=1` | replacement |
| 18:07:28.506 | `reading beam_hi gen=2 seq=1 initial clear` | recovered |

- Kill to the replacement's first reading: about **0.64 s** (target: 10 s).
- beam_lo (2924) and door (2926) kept their gen 1 workers for the whole
  session; episodes kept being classified after the restart (#68 to #70).

## Shutdown with Ctrl+C

The hub was stopped with Ctrl+C in its terminal, so the workers got
SIGINT too (same process group; see `hub-bench-2026-12-03.md`). beam_lo's
BYE was logged 8 ms before `hub stopping`, and the hub correctly scheduled
no restart for it (roadmap J1 step 5). All three workers exited with
status 0; final line: `hub stop: episodes=70 readings_applied=848
timing_faults=0 invalidations=0 discarded=0 worker_stops_and_failures=4
restarts=1`.

## Other observations

- Readings: 603 beam_lo, 199 beam_hi, 42 door (41 door changes). No timing
  faults, discards, invalidations, malformed messages, or worker errors.
- Episodes: 70 total; 42 DEGRADED and 14 TIMED-OUT, almost all while the
  beams were misaligned (they rested at `blocked`, so episodes ran to the
  30 s limit and the timed-out beam was then ignored until it cleared).
- Once both beams rested at `clear`, the labels matched the actions: the
  first clean pet-sized episode was #39 (17:58:51) and the first clean
  human-sized was #45 (18:02:51). Of the 22 clean episodes: 11 pet-sized,
  6 human-sized, 5 uncertain (upper beam only, which has no label of its
  own).
- beam_hi still produced bursts of blocked/clear edges 2 to 5 ms apart
  (e.g. 18:04:04, 18:04:08, 18:04:29), more than beam_lo did by the end.
  Likely marginal alignment; for roadmap C1, not investigated here.
- Episodes are logged about 200 ms after their decision time, because the
  hub classifies only up to the workers' progress watermark and the
  workers report progress every 200 ms (`-P 200`).
