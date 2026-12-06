# Evaluation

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
