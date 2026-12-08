# Evaluation

## C2: Doorway classification accuracy

We ran 30 scored live trials at the mounted doorway: 15 human passes, then 15 pet-sized passes using a hand as a stand-in for a pet. A six-trial pilot came first and is not scored. **We kept the existing classifier thresholds after the pilot** (1000 ms quiet window, 30 ms minimum block, 30 s maximum episode).

| Expected | Predicted human-sized | Predicted pet-sized | Predicted brief | Predicted uncertain | Correct |
|---|---|---|---|---|---|
| Human-sized (15) | 14 | 0 | 0 | 1 | 14/15 |
| Pet-sized (15) | 0 | 13 | 2 | 0 | 13/15 |

**Overall: 27 of 30 correct (90%)**, meeting our goal of at least 90%. No human was labeled pet-sized, or the reverse. All three misses fell short of the 30 ms minimum:

- **Human labeled uncertain (episode #9):** both beams were blocked, but together for only 20 ms.
- **Pet-sized labeled brief (episodes #20 and #22):** the hand blocked the lower beam for only 15 ms and 17 ms.

This is a small test with hand passes instead of a real pet, so accuracy with real pets is not measured.

Evidence: [C2 note](evidence/c2-doorway-20261206.md), [scored log](evidence/c2-scored-20261206-135513.log).

## C3: Interrupt-driven input vs. polling (Mechanism B)

### Methods

We compared `sensortest` using edge events with `sensortest` polling every 10 ms, idle and under CPU load, in 60-second live runs on the Pi. The load was the same in both tests: one `yes >/dev/null` process per CPU reported by `nproc`, four on this Pi. CPU use and latency were measured separately:

- **CPU:** all three sensors, with no planned sensor changes.
- **Latency:** the installed lower beam, blocked and cleared by hand. The delay is from Linux's timestamp for the pin change to when `sensortest` noticed it. During polling, Linux's edge recording was on only to provide that reference timestamp; it never triggered a check.

### Results

| | Edge, idle | Polling, idle | Edge, loaded | Polling, loaded |
|---|---|---|---|---|
| CPU seconds (about 60 s run) | 0.005 | 0.079 | 0.004 | 0.071 |
| CPU percent of one core | 0.008% | 0.132% | 0.007% | 0.118% |
| Latency samples | 120 | 128 | 156 | 144 |
| Missed changes | 0 | 0 | 0 | 4 |
| Mean latency (ms) | 0.026 | 5.469 | 0.017 | 4.849 |
| Median latency (ms) | 0.027 | 5.604 | 0.018 | 4.658 |
| p95 latency (ms) | 0.031 | 9.450 | 0.024 | 9.391 |
| Max latency (ms) | 0.039 | 9.944 | 0.038 | 9.820 |

Edge events used less CPU and noticed changes in under 0.04 ms. Polling took about 5 ms on average and just under 10 ms at most, as expected from a 10 ms interval. Both meet our goal of p95 below 100 ms, idle and loaded. Polling's CPU cost was also small, so edge events' main advantages here are faster detection and not missing brief changes.

### Limitations

- The four misses are two flickers (0.58 ms and 5.63 ms) that fit between polling checks. We cannot say load caused them: the changes were made by hand in separate runs.
- There was one run per condition, so small idle-vs-loaded differences are not meaningful.
- The latency excludes any delay before Linux's timestamp, and log writes were held until each run ended.
- The CPU test's raw files do not record its exact command or load; the load above was confirmed by Cole, who ran it.

Details: [C3 summary](evidence/c3-mechanism-b-20261206.md). Raw evidence: [CPU runs](evidence/c3-cpu-20261206-141517/), [latency runs](evidence/c3-latency-20261206-155247-measure/).

## C4: Door switch debounce

### Methods

We recorded the installed door switch in two separate live runs: raw (no debounce) and with the normal 50 ms kernel debounce. In each, we opened and closed the door five times, wiggled it near the switch point, then held it open.

### Results

| | Raw | Filtered (50 ms) |
|---|---|---|
| Transitions, five normal cycles | 20 | 10 |
| Transitions, wiggle and final open | 77 | 45 |
| States shorter than 50 ms, wiggle | 38 | 0 |

With the filter on, all five cycles registered as exactly ten transitions, and the last logged state was open, with no change for 12.4 s. In the raw run, every closing (24 of 24) flickered: closed for about 0.02 ms, open for about 0.01 ms, then closed. The filtered run had no state shorter than 80 ms.

**Polling-mode replay, not a live result:** running the raw trace through polling mode's software debounce rules reported every opening and closing once, 50 to 60 ms after its first raw edge. The product uses kernel debounce instead.

### Limitations

- The runs used different movements, so they do not show the kernel filter's delay or that it suppressed a particular flicker. That needs raw and filtered records of the same movement.
- Flicker lengths come from Linux timestamps and may be limited by interrupt handling time.
- The raw run has one unexplained repeated closing during the pause.

Details and raw evidence: [C4 note](evidence/c4-door-debounce-20261206.md).

## Worker failure and recovery (Mechanism E)

### How a failure is handled

Each sensor has its own `sensord` worker process, connected to the hub by its own Unix-domain socket. When a worker dies:

1. **The hub notices.** The worker's end of the socket closes when the process dies, so the hub's next `recv()` returns end-of-file and the hub logs `worker-failed <sensor> gen=N reason=exited`. It also collects the dead process with `waitpid()` and logs how it ended (`worker-exit ... signal=9`). A worker that hangs instead of dying is caught by a 3 s timeout with no progress message (`reason=stall`), and one that fails but keeps running is sent SIGKILL 3 s after failing.
2. **The sensor becomes unavailable.** The hub tells the classifier the sensor is **unknown** from the last time the worker promised it had sent everything (`unavailable ... unknown from t=...`). No made-up state is fed in. The other two workers keep running and their readings keep being classified. An episode that overlaps the gap is labeled `uncertain` and marked `DEGRADED`.
3. **A replacement starts.** Once the old process is collected, the hub waits a backoff delay (0.5 s the first time, doubling to at most 30 s if the sensor keeps failing, and back to 0.5 s after a worker has run 60 s). It then starts a new worker with the next generation number (`gen`) on a new socket. Late messages from the old generation are discarded.
4. **The sensor is back.** The replacement reads the line's current level and sends an `initial` reading. From that reading on, the classifier uses the sensor again.

### Results: `kill -9` of a live worker

Two live runs on Jonah's Pi with the real workers and sensors (beams on the bench, not mounted). Each time the upper-beam worker (`beam_hi`) was killed with `kill -9` while the hub was running.

| | Run 1 | Run 2 |
|---|---|---|
| Kill (`kill -9`) | 17:40:01.214 | 18:07:27.869 |
| Hub detected it (`worker-failed`) | +1 ms | +1 ms |
| Restart delay used | 500 ms | 500 ms |
| Replacement started (gen 2, new pid) | +515 ms | +626 ms |
| **First reading from the replacement** | **+526 ms** | **+637 ms** |
| Sensor unknown to the classifier (from last promise to the new `initial`) | 0.71 s | 0.78 s |
| Other workers (beam_lo, door) | same pid, no failures | same pid, no failures |

Both are well inside our 10 s recovery target (DESIGN.md section 6). Run 2, from the 27-minute live session (2026-12-06; the date and the hub's monotonic time are trimmed from each line):

```
18:07:27.870 worker-failed beam_hi gen=1 reason=exited unknown_from=2392.797550331 kill=no
18:07:27.870 unavailable beam_hi gen=1: classifier sees it as unknown from t=2392.797550331
18:07:27.974 worker-exit beam_hi gen=1 pid=2925 signal=9
18:07:27.979 restart-scheduled beam_hi after gen=1 backoff=500ms
18:07:28.495 worker-started beam_hi gen=2 pid=3022
18:07:28.495 restarted beam_hi gen=1->2 pid=3022 restarts=1
18:07:28.506 reading beam_hi gen=2 seq=1 initial clear t=2393.581258331 rx=2393.591333071
```

Classification continued afterwards with the new worker: the next two episodes were `#69 human-sized` (both beams, 18:07:57) and `#70 pet-sized` (lower beam only, 18:08:16).

### Results: repeated and unusual failures

Scripted runs on the same Pi (`evidence/hub-j1-stress-2026-12-06.md`), with no hand actions:

| Fault injected | What the hub did |
|---|---|
| Upper-beam GPIO line held by another program, so every new worker failed at once (`code=2 fatal`) | Waited 0.5, 1, 2, 4, 8, then 16 s between attempts (no tight loop). The line was released at 18:17:52; the next attempt at 18:18:04 got it and sent its `initial` reading 11 ms later. |
| Every worker killed as soon as it started, for 150 s (30 kills) | Delays grew to the 30 s cap and stayed there; all three sensors recovered afterwards. Hub before and after: 7 open files, 3 children, 0 zombies, 1600 kB RSS. No leak. |
| A worker that closes its socket but keeps running | Detected 5 ms after it started; SIGKILLed 3.006 s later (`still running 3006ms after failing; SIGKILL`), then replaced. |
| A kill after the workers had run for 65 s | Restart delay back to 500 ms: the 60 s reset works. |

The health reports (added in J2) also show a failure while it is happening. In a 36 s run with 10 s reports, a planned kill of the upper-beam worker showed up as `health beam_hi down gen=4 pid=0 restart_count=3` with `workers_up=2/3`, and the next report as `health beam_hi up gen=5 pid=4733 restart_count=4` (`evidence/hub-j2-health-2026-12-06.md`; the restart count was already 3 because of an unrelated edge flood from a loose beam).

### Result in the 48-hour soak

Cole ran the planned fault on his mounted Pi during the soak: at 2026-12-07 20:30:17 (local), about 23.5 h into the run, he sent `kill -9` to the upper-beam worker (pid 46945). This was a live run with mounted sensors, not a bench test. Times are measured from the hub's `worker-failed` line, because the kill time was only recorded to the second:

| Step | Time after the hub detected the failure |
|---|---|
| Hub detected it (`worker-failed`, `unavailable`) | 0 ms |
| Restart scheduled (500 ms delay) | +6 ms |
| Replacement started (gen 9, pid 48764) | +600 ms |
| **First reading from the replacement** | **+611 ms** |
| Sensor unknown to the classifier (from last promise to the new `initial`) | 0.79 s |
| Other workers (beam_lo, door) | not restarted by the kill |

```
20:30:17.015 worker-failed beam_hi gen=8 reason=exited unknown_from=119225.491495324 kill=no
20:30:17.015 unavailable beam_hi gen=8: classifier sees it as unknown from t=119225.491495324
20:30:17.015 worker-exit beam_hi gen=8 pid=46945 signal=9
20:30:17.021 restart-scheduled beam_hi after gen=8 backoff=500ms
20:30:17.615 worker-started beam_hi gen=9 pid=48764
20:30:17.615 restarted beam_hi gen=8->9 pid=48764 restarts=8
20:30:17.626 reading beam_hi gen=9 seq=1 initial clear t=119226.277609911 rx=119226.287679302
20:31:18.329 reading beam_hi gen=9 seq=306 edge blocked t=119286.991177546 rx=119286.991231638
20:31:18.357 reading beam_hi gen=9 seq=308 edge clear t=119287.019377202 rx=119287.019410090
```

The last two lines are Cole blocking and clearing the upper beam by hand a minute later: the new worker reported real edges. This matches the bench runs (first reading 526 ms and 637 ms after the kill).

`gen=8` and `restarts=8` mean the upper-beam worker had already been replaced 7 times during the soak before this planned kill. Those were not planned. Their cause will be taken from the full soak log when the run ends.

Evidence: [screenshot and transcribed lines](evidence/soak-kill-2026-12-07/). The lines above are typed from Cole's screenshot; the raw soak log will be added when the soak ends.

### Limitations

- The live kills were on Jonah's Pi with the beams on the bench, not mounted, and nobody was in the doorway during the gap. That an episode overlapping the gap is labeled `uncertain` and `DEGRADED` is shown only by a SIMULATED test (`test_worker_exit_others_continue` in `src/hub/test_hub.c`).
- After a long fault, recovery can take up to the 30 s delay cap instead of under 1 s: in the busy-line run the line was free at 18:17:52 but the worker only came back at 18:18:04. The 10 s target holds for a single crash, not after repeated failures.
- When a worker reports lost edges after a quiet period, the hub currently treats the report as a timing fault and drops that worker (it is then restarted as above). This is an open question in DESIGN.md (J3 status).
- Three live kills of one sensor (two on the bench, one in the soak) are a small sample. A retry after a `socketpair` or `fork` failure is in the code but was not tested.

Evidence: [first kill](evidence/hub-j1-restart-2026-12-06.md), [live session](evidence/hub-j1-live-session-2026-12-06.md), [stress runs](evidence/hub-j1-stress-2026-12-06.md), [health reports](evidence/hub-j2-health-2026-12-06.md).
