# C3: edge events vs. 10 ms polling (Mechanism B), 2026-12-06

Both modes of `tools/sensortest`, on live sensors on the Pi. CPU use and detection latency were measured in **separate** tests. All eight final runs (four CPU, four latency) completed.

## Results

| | Edge, idle | Polling, idle | Edge, loaded | Polling, loaded |
|---|---|---|---|---|
| **CPU test (about 60 s each)** | | | | |
| CPU seconds (user + system) | 0.005 | 0.079 | 0.004 | 0.071 |
| CPU percent of one core | 0.008% | 0.132% | 0.007% | 0.118% |
| **Latency test (60 s each)** | | | | |
| Changes recorded by Linux | 120 | 128 | 156 | 148 |
| Timed samples | 120 | 128 | 156 | 144 |
| Missed changes | 0 | 0 | 0 | 4 |
| Mean (ms) | 0.026 | 5.469 | 0.017 | 4.849 |
| Median (ms) | 0.027 | 5.604 | 0.018 | 4.658 |
| p95 (ms) | 0.031 | 9.450 | 0.024 | 9.391 |
| Max (ms) | 0.039 | 9.944 | 0.038 | 9.820 |

CPU percent is CPU seconds divided by elapsed time. The raw `.cpu` files show it cut to two decimals (0.00%, 0.13%, 0.00%, 0.11%). p95 is the nearest-rank value. No change in any latency run was ambiguous, and Linux dropped no records. Missed changes have no latency, so they are not in the statistics.

## Test conditions

- Raspberry Pi 5, 4 CPUs, Debian 13, kernel 6.18.50+rpt-rpi-2712, `ondemand` CPU governor for the latency test.
- **CPU test** (14:15 to 14:19): all three sensors watched, with **no planned sensor changes**. The logs show none occurred. This is the cost of waiting, not of handling events.
- **Latency test** (15:52 to 15:57): the installed lower beam (`beam_lo`, GPIO17), blocked and cleared by hand. Each block and each clear is one change.
- **Load:** the same in both tests: one `yes >/dev/null` process per CPU reported by `nproc`, four on this Pi. The latency test's `conditions.txt` records this. The CPU-test files do not; Cole, who ran both, confirmed it.
- The latency build was commit d18b118 plus the `-t` timing test, committed together with this file. Rebuilding that source gives the same binary hash as in `conditions.txt`.

## Commands

Latency test, from the repository root:

```
tools/sensortest/latency.sh measure 'for ((i=0; i<$(nproc); i++)); do yes >/dev/null & done; wait'
```

It runs these for 60 s each, idle and then loaded:

```
./sensortest -t <run>.csv              # edge events
./sensortest -t -p -i 10 <run>.csv     # polling
```

CPU test: the exact command line was not saved. The logs show `sensortest` in normal edge-event mode and in polling mode at 10 ms.

## What the latency is

It runs from **Linux's timestamp for the pin change** to **when `sensortest` noticed it**, both on CLOCK_MONOTONIC. It does not include the time from the beam physically being cut to Linux's timestamp.

- **Edge:** noticed when the read that returned the alert finished.
- **Polling:** noticed when the first check that read the new level finished.

Normal polling does not use Linux's edge recording. **It was turned on during the polling latency runs only to provide reference timestamps.** The program collected those records after each check, and they never triggered a check. It was off in the CPU test's polling runs.

Results were held in memory until each run ended, so saving logs did not delay detection.

## The four polling misses under load

They are two brief flickers, each a clear and then a block (`poll-loaded.csv`):

| seq | Beam clear for | Clear to blocked (last digits of time, ms) | Checks on either side (ms) |
|---|---|---|---|
| 88, 89 | 0.580 ms | 709.554 to 710.135 | about 700.60 and 710.60 |
| 106, 107 | 5.630 ms | 144.309 to 149.938 | about 140.60 and 150.60 |

Both fit between two checks on the normal 10 ms schedule, so polling would be expected to miss them even when running on time. Individual check times were not saved; the ones above are inferred from the 10 ms schedule of neighboring detections.

**This does not show that load caused the misses.** The beam was moved by hand in separate runs, so each run had different changes. The idle polling run had no two changes closer than 99 ms, so it had no flicker to miss.

## Limitations

- One run per condition, one sensor, hand-made changes that differed between runs.
- Comparisons between idle and loaded are weak. For example, edge latency was slightly lower under load; we did not test why.
- The longest gap between polling checks was 10.307 ms idle and 15.410 ms loaded. A change during such a gap could wait longer than 10 ms; none did here.
- CPU totals are a few milliseconds in the edge runs, so the ratio between modes is approximate.
- `sensortest` was measured alone, not the hub and workers.

## Raw files (unchanged)

- CPU test: [`c3-cpu-20261206-141517/`](c3-cpu-20261206-141517/)
- Latency test: [`c3-latency-20261206-155247-measure/`](c3-latency-20261206-155247-measure/)
- Pilot, **not in any number above**: [`c3-latency-20261206-154612-pilot/`](c3-latency-20261206-154612-pilot/). Two 15 s idle runs to check the setup.
