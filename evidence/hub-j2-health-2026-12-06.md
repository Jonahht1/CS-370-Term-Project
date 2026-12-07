# Hub health reports (J2), live runs on the Pi, 2026-12-06

**Live runs of the real hub and real `sensord` workers on the real GPIO
lines. No replayed, synthetic, or simulated data.** Jonah's Raspberry Pi 5
(DietPi, Debian 13, kernel 6.18.50+rpt-rpi-2712, gcc 14.2.0, libgpiod
2.2.1). This is the **portable demo Pi**: the beams were loose on the bench,
not mounted or aligned, and nobody was operating the sensors. These runs
check the health reports and the hub's memory over hours. They are **not**
the 48-hour soak and say nothing about classification accuracy.

Both logs are unchanged byte-for-byte copies of what the hub wrote:

```
629a3f6240c7b498fafd1491c55ef4f6b311d8c76d3a2b0e5898bbb46558b397  hub-j2-hours-2026-12-06.log       (from /root/j2-run/hub-j2-hours.log)
43a8fb4a79857e410b77f0bbe75980fb50b93c1438f0a53e67fe271105d72733  hub-j2-live-flood-2026-12-06.log  (from src/hub/live-j2.log)
```

## Run 1: 4 h 53 min with the default 15-minute interval

- Hub from commit bc2fed7 (branch `j2-health-reports`), started 18:46:00
  UTC in the background (`setsid -f`) as
  `./hub -w ../sensord/sensord -l /root/j2-run/hub-j2-hours.log`
  (default `-R 900`), stopped with SIGTERM at 23:39:14 UTC.
- **21 reports:** the first 5 s after start, then every 900 s (gaps 900.03
  to 900.08 s), and a final one just before `hub stopping`.
- **Memory did not grow.** RSS was the same in every one of the 21 reports:

  | Process | RSS, every report | CPU at 5 s | CPU at end (17 593 s) |
  |---|---|---|---|
  | hub | 1600 kB | 0 ms | 2800 ms |
  | beam_lo worker | 1568 kB | 0 ms | 1050 ms |
  | beam_hi worker | 1568 kB | 0 ms | 1080 ms |
  | door worker | 1600 kB | 0 ms | 1050 ms |

  The hub's CPU grew at a steady 130 to 160 ms per 15 minutes (about 0.016%
  of one core). The workers' CPU is mostly their 200 ms progress messages.
- **No faults:** all three workers stayed on gen 1 (`restart_count=0`,
  `restarts_total=0`, `failures=0`, `overflows=0`, `timing_faults=0`).
  `progress_age` was never above 200 ms.
- **Activity:** both beams started `blocked` (loose, not aligned). beam_hi
  had 16 edges in two bursts (19:30 and 20:06 UTC); beam_lo and the door
  never changed. The 3 episodes were all `uncertain`, `DEGRADED TIMED-OUT`,
  which fits beams resting at `blocked` (as in
  `hub-j1-live-session-2026-12-06.md`). The report totals
  (`episodes=3 uncertain=3 degraded=3`, beam_hi `readings=17 edges=16`)
  match the episode and reading lines in the log.
- **Orderly end:** final report, `hub stopping`, every worker `bye` and
  `status=0`, then `hub stop: episodes=3 readings_applied=22 ...
  restarts=0`.

## Run 2: 36 s with `-R 10`, during a beam_lo edge flood

A short first live check, run just before the commit with the J2 code
(reports every 10 s), 18:40:18 to 18:40:54 UTC. The script started the hub,
waited 22 s, sent `kill -9` to the beam_hi worker on purpose, waited 14 s,
and sent SIGTERM to the hub. It is kept because the reports also caught a
problem nobody caused on purpose.

- **The deliberate kill (18:40:40.5)** hit beam_hi gen 4. The next report
  showed it: `health beam_hi down gen=4 pid=0 restart_count=3` and
  `workers_up=2/3`. gen 5 started 4 s later (the backoff had grown from
  the earlier failures), and the following report showed
  `health beam_hi up gen=5 pid=4733 restart_count=4`.
- **The flood (not caused on purpose).** From the first second, beam_lo
  produced a flood of edges: 1106 readings, **106 `worker-error beam_lo ...
  code=5`** (`DM_ERR_EVENTS_LOST`: sequence gap or repeated edge), and
  **92 beam_lo timing faults** in 36 s.
- The ordering queue overflowed (`overflows=4`). The overflow policy
  dropped the **quiet, healthy** workers: `worker-failed door gen=1
  reason=overflow` and `worker-failed beam_hi gen=1 reason=overflow`, while
  beam_lo itself failed for `reason=timing`. All three were restarted
  (J1), and the same thing happened again 13 s later. Of the 8 restarts,
  **7 came from the flood** and 1 from the deliberate kill.
- The reports showed it plainly (`restarts_total` 3 -> 6 -> 7 -> 8,
  `failures`, `overflows`, `timing_faults`), and the hub's RSS stayed at
  1600 kB.
- Right after this run, with the hub stopped, `gpiomon` saw 0 edges in 5 s
  on each of GPIO17, 22, and 27, so the flood had stopped by then. Likely
  cause: the loose beam_lo receiver sitting at the edge of its beam (Jonah:
  the beams were not attached to anything and may have shifted). Not
  investigated further.

## Against the J2 "done when" checks (`DESIGN.md` section 9)

- SIMULATED test with a short interval, counts matching the injected
  events, and the new pid, gen, and restart count after a restart:
  `test_health_reports()` in `src/hub/test_hub.c` (passes with `make test`
  and `make asan` on the Pi).
- A worker exiting while its `/proc` files are read: `proc_usage()` prints
  `?` if a file cannot be opened or parsed. That path is in the code, but no
  test races a worker exit against the read on purpose.
- Live run of a few hours with reports at least hourly and RSS that does
  not keep growing: run 1 above.

## Open questions for the soak (for Cole, not fixed here)

- **Overflow drops the healthy workers.** When one sensor floods, `order.c`
  drops the workers that are holding back the queue, which are the quiet
  ones. On a mounted beam this may never happen, but a flicker during the
  48-hour run would restart the healthy sensors.
- **beam_lo timing faults under a flood.** 92 edges arrived timestamped
  before beam_lo's own earlier progress promise. Worth a look in `sensord`
  together with the `code=5` events.
- **Log volume.** 90 identical `code=5` lines were logged within one second
  (18:40:18) and 16 more at 18:40:31. That
  belongs with log retention and readable error names (J3).
