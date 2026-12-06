# Hub worker-restart (J1) stress checks, 2026-12-06

**Live runs of the real hub on the Pi. Parts 1 and 3 use the real
`sensord` workers on the real GPIO lines; part 2 uses a deliberately broken
stand-in worker (a 3-line shell script, below), not sensor data. No
replayed, synthetic, or simulated readings.** Jonah's Raspberry Pi 5
(DietPi, Debian 13, kernel 6.18.50+rpt-rpi-2712, gcc 14.2.0, libgpiod
2.2.1), hub from commit 9a9e474, sensors on the bench, not mounted. No hand
actions: the faults were all injected by `hub-j1-stress-2026-12-06.sh`
(run as `bash /root/j1stress.sh`), which is saved here unchanged.

These cover the J1 behaviors the SIMULATED tests and the first live checks
did not: the 30 s backoff cap, the reset after 60 s of running, the SIGKILL
of a failed worker that does not exit, repeated failures with a real worker,
and leaks over many restarts. They are short runs, not the 48-hour soak.

```
e86c40f090aced9a28b7150558b8c23539831f391d9754968aa78eb083349b19  hub-j1-stress-2026-12-06-busy-line.log  (from p1-busy.log)
9101f6e4e83f27547af1573de9e6b645f5815c8c29f6db4e2a7f9be76446c100  hub-j1-stress-2026-12-06-no-exit.log    (from p2-noexit.log)
840033f1147d8c2f032865bb53f2bedbe608d4ccd11ebe274f631e414fb4b543  hub-j1-stress-2026-12-06-churn.log      (from p3-churn.log)
2f1a7dd981327408312a4a3c60a6cc7a19189be8770dcb1878ed24bf63cc6928  hub-j1-stress-2026-12-06.sh
```

## Part 1: GPIO22 held busy, then released (18:17:32 to 18:18:09)

`gpiomon -c gpiochip0 22` held beam_hi's line while the hub started.

- Every beam_hi worker failed at once with `worker-error beam_hi gen=N
  code=2 fatal` (line request refused) and exited with status 1; beam_lo and
  door ran normally.
- Restart delays: **500, 1000, 2000, 4000, 8000, 16000 ms** (gens 1 to 6).
  No tight loop.
- The line was released at 18:17:52. The next scheduled attempt, gen 7 at
  18:18:04.412, got the line and reported `initial` 11 ms later.
- Observation for `EVALUATION.md`: recovery came 12 s after the fault
  cleared, because the hub was in a 16 s wait. After a long fault, recovery
  can take up to the 30 s cap; the 10 s target applies to a single crash.
- Observation for J3: the log says only `code=2`; it should name the cause
  (line busy).

## Part 2: a worker that closes its socket but keeps running (18:18:09 to 18:18:14)

Worker program (`-w closer.sh`), used for all three sensors:

```
#!/bin/sh
exec 3>&-
exec sleep 30
```

- Each failure was detected 5 ms after start (`worker-failed ...
  reason=exited kill=no`; socket end-of-file, process still alive).
- **3.006 s** later the hub logged `worker <sensor> gen=1 still running
  3006ms after failing; SIGKILL` for all three, reaped them (`signal=9`),
  and restarted each after 500 ms.
- At SIGTERM the gen 2 processes (failed but still running) got SIGTERM and
  were reaped (`signal=15`); no `sleep 30` process was left afterwards.

## Part 3: every worker killed as soon as it started, for 150 s (18:18:14 to 18:22:01)

The script ran `kill -9` on every `sensord` process every 0.25 s for 150 s
(30 kills), then stopped, waited for recovery, waited 65 s, and killed
beam_hi once more.

- Restart delays, identical for each sensor: **500, 1000, 2000, 4000,
  8000, 16000, 30000, 30000, 30000, 30000 ms**. The cap holds.
- After the churn all three workers came back (gen 11) and reported
  `initial` readings.
- Leak check, hub process:

  | | Before churn | After 30 restarts |
  |---|---|---|
  | Open fds | 7 | 7 (stdin/out/err, log, 3 sockets) |
  | Children | 3 | 3 |
  | Zombies | 0 | 0 |
  | VmRSS | 1600 kB | 1600 kB |

- After the workers had run 65 s, the next kill was scheduled with
  **backoff=500ms** (`restart-scheduled beam_hi after gen=11`): the 60 s
  reset works.
- `hub stop: ... timing_faults=0 invalidations=0 discarded=0
  worker_stops_and_failures=34 restarts=31`; exit status 0.

## Still not covered

- Retry after a `socketpair` or `fork` failure (hard to cause on purpose).
- A degraded episode in the gap with real beams (needs a hand in the beam
  during a kill; covered only by the SIMULATED test).
- Unplugging a sensor (the shared real-fault test).
