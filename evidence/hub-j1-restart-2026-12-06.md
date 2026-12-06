# Hub worker restart (J1), live check, 2026-12-06

**Live run with the real `sensord` workers on the real GPIO lines. No
replayed, synthetic, or simulated data.** Jonah ran the hub from commit
4d88335 (branch `j1-worker-restart`) on his Raspberry Pi 5 (DietPi,
Debian 13, kernel 6.18.50+rpt-rpi-2712, gcc 14.2.0, libgpiod 2.2.1),
sensors on the bench, **not mounted in a doorway**. This is the J1 first
milestone check from `DESIGN.md` section 9: `kill -9` one live worker and
watch the hub replace it while the other two keep running. It is not an
accuracy trial and says nothing about long-term reliability.

The log is an unchanged byte-for-byte copy of what the hub wrote (run in
`src/hub/` as `./hub -w ../sensord/sensord -l live-j1.log`):

```
78a38d76fdcacff3c2af7f64b935a9b5c4092e9722fc7122f27d54020ae7b5ce  hub-j1-restart-2026-12-06.log  (from live-j1.log)
```

## What was done

1. Started the hub; it started three workers (beam_lo 2895, beam_hi 2896,
   door 2897), each reporting an INITIAL reading.
2. About 3 s later, `kill -9 2896` (beam_hi gen 1) at 17:40:01.214.
3. About 4 s later, SIGTERM to the hub alone.

## What the log shows

| Time | Line | Meaning |
|---|---|---|
| 17:40:01.215 | `worker-failed beam_hi gen=1 reason=exited` | failure detected (1 ms after the kill) |
| 17:40:01.215 | `worker-exit beam_hi gen=1 pid=2896 signal=9` | old worker reaped |
| 17:40:01.221 | `restart-scheduled beam_hi after gen=1 backoff=500ms` | first restart delay |
| 17:40:01.229 | `unavailable beam_hi gen=1 ... unknown from t=746.103352590` | classifier sees beam_hi as unknown (degraded) |
| 17:40:01.729 | `worker-started beam_hi gen=2 pid=2903` / `restarted ... restarts=1` | replacement, new gen and pid |
| 17:40:01.740 | `reading beam_hi gen=2 seq=1 initial blocked` | recovery: first reading from the replacement |

- Kill to the replacement's first reading: about **0.53 s** (target in
  `DESIGN.md` section 6: within 10 s).
- beam_lo (2895) and door (2897) kept their gen 1 workers the whole run,
  with no failures.
- Shutdown: all three workers (including gen 2) sent BYE and exited with
  status 0; `hub stop ... restarts=1`; no worker or hub process left.

## Caveats

- No beam or door activity during the run, so there are no episodes; the
  degraded-episode behavior during the gap is covered only by the
  SIMULATED test (`test_worker_exit_others_continue` in `test_hub.c`).
- Both beams read `blocked` at startup, as in some earlier bench runs
  (see roadmap C1). This run did not depend on beam alignment.
- The real worker was built with `make -C src/sensord sensord
  GPIOD_LIBS=-lgpiod` because `pkg-config` is not installed on this Pi;
  without it the Makefile silently drops the libgpiod link flags (a J4
  README/Makefile item).

On the same Pi and commit, `make test` and `make asan` passed in
`src/classifier`, `src/sensord`, and `src/hub` (hub process tests: 111
checks, 0 failed, repeated 3 more times with no failures).
