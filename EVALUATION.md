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
