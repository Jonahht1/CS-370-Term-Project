# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project status

CS 370 (Operating Systems, CSU) term project for a two-person team. The assignment spec is not in the repo; the team will provide relevant requirements as work proceeds. The device is a camera-free doorway monitor that distinguishes person-sized from pet-sized entries (see `PROBLEM.md`). Planned mechanisms are B (interrupt vs. polling) and E (multi-process + supervisor). Mechanism E (one shared `sensord` worker per sensor, plus a hub that orders readings, runs the classifier, writes all logs, and supervises; one SOCK_SEQPACKET socketpair per worker) has a **working first version**: three workers and a hub that receives and orders their readings, runs the classifier, logs results, detects worker failures, restarts a failed worker with backoff while the others keep running (J1, 2026-12-06), writes periodic health reports (J2, 2026-12-06), names the cause of startup and GPIO errors and rotates its log without ever deleting it (J3, 2026-12-06), and shuts down cleanly. Design: `DESIGN.md` section 2. **Remaining work, with per-task completion checks: `DESIGN.md` section 9 (roadmap).** Keep this file current as the design, commands, and ownership map evolve. The spec requires this file to be checked in and kept current across milestones.

The deliverable is a Raspberry Pi device with at least two sensors, running software the team wrote, that solves a real problem for a specific, nameable user. The test the spec keeps applying is: "who wants this, and why doesn't a phone app already solve it?"

## Hard constraints (graded; do not violate)

- **No model in the product.** The shipped code may not call any LLM, cloud inference API, or hosted model. It may not embed a pretrained model unless the design doc petitions for one and the petition is approved. All detection, diagnosis, and decision logic must be the team's own code: statistics, DSP, state machines, fusion rules. Math-primitive libraries (FFT, linear solvers) are fine. Claude Code is required in the *workflow*. It must never be part of the *product*.
- **No network dependence.** The device must work with the network unplugged. The only network activity allowed is serving its own LAN interface (CLI or dashboard). A grader should be able to confirm this from the source tree in about a minute.
- **Intelligence beyond a threshold.** If a single `if` could do it, it doesn't count.
- **Two sensors that cooperate.** They must be physically distinct and fused into one decision, correlated against each other, or feed one pipeline whose behavior depends on both. Two independent demos don't count.
- **At least two "below the application layer" mechanisms**, implemented by the team and measured in the evaluation:
  - A: kernel module / character driver
  - B: interrupt-driven input vs. polling comparison
  - C: SCHED_FIFO/RR real-time path
  - D: custom crash-consistent storage (ring buffer, append log, or FUSE)
  - E: multi-process sensors + IPC hub + supervisor that survives any child dying
  - F: high-rate no-drop SPSC/lock-free ring
- **Systems core in C17 or C23**, clean under `-Wall -Wextra -Werror`. ASan/valgrind findings cap a component's score at 50%. Other languages are allowed only in the interface layer, and no graded mechanism may live there.
- **48-hour unattended soak.** Logs must show a timestamped startup, a heartbeat at least hourly (liveness, RSS, cumulative event counts), at least one injected fault (unplugged sensor or `kill -9`) with detection, degradation, and recovery visible, and an orderly end state. Design every daemon to be supervisable and leak-free over days.
- **Label replayed or synthetic data everywhere it appears** (logs, report, demo). The soak and the live demo must use live sensors.

## Working rules for Claude

- Each partner is graded individually on defending their own code line by line and making live modifications to it. Keep diffs small, explain the reasoning, and plan before multi-file or algorithmic changes.
- For hardware problems, work from pasted evidence (`dmesg`, timing captures, `/proc/interrupts`, `i2cdetect`) rather than guessing about sensor behavior. Hardware details are where the agent tends to be confidently wrong.
- Pi GPIO is 3.3 V and not 5 V tolerant, and the Pi has no analog inputs. Flag any wiring suggestion that involves 5 V parts (e.g., the HC-SR04 echo needs a voltage divider) or analog sensors (they need an ADC such as the MCP3008).
- Never weaken, skip, or delete a test to make a suite pass.
- Git: aim for 40+ meaningful commits with both partners well represented. Never make a single squash or "final submission" commit.

## Required repo artifacts (by M5)

- `Makefile` and a `README.md` that take a TA from a clean Pi to the running system
- `PROBLEM.md` (M1 memo; template in the spec's Appendix C)
- `DESIGN.md` (M2), with a changelog of what the M2 version got wrong
- `EVALUATION.md`
- Raw soak logs
- Per partner: `PROMPTLOG.md`, `REFLECTION.md`, and raw `.jsonl` transcripts copied out at every milestone M1–M5. Transcripts are purged after 30 days by default.

## Hardware (Pi 5, `/dev/gpiochip0`)

| Sensor | GPIO (pin) | Bias | Debounce | HIGH / LOW |
|---|---|---|---|---|
| `beam_lo` IR break-beam | 17 (11) | disabled | none | clear / blocked |
| `beam_hi` IR break-beam | 22 (15) | disabled | none | clear / blocked |
| `door` magnetic reed | 27 (13) | pull-up | 50 ms | open / closed |

- The beams are mounted stacked vertically in the doorway (`beam_lo` at 18 in, `beam_hi` at 5 ft 4 in; C1, `evidence/c1-doorway-20261206.md`) to tell human-sized from pet-sized activity. They are **not** used for movement direction.
- Beam receivers reach the GPIO through 100kΩ voltage dividers, so internal pulls must stay disabled. The reed switch only shorts to ground, so it needs the pull-up.
- Beams are not debounced, because delaying edges would distort when both beams are blocked together.

## Current code

- `tools/beamtest/`: original single-beam test (GPIO17), kept as a reference.
- `tools/hubview/` (Jonah, 2026-12-07): `hubview.py` follows a hub log and prints it as readable colored events (failures, restarts with recovery time, episodes, one status line per health report); `demo.sh` starts the hub if none is running, then the viewer. Python, display only: it reads the log and is not part of any graded mechanism.
- `tools/sensortest/`: monitors all three sensors in one libgpiod v2 line request and appends timestamped state changes to a persistent log (`events.log` by default, gitignored; fsync'd after each batch). Two input modes for Mechanism B:
  - default, edge events: kernel edge detection and timestamps, 50 ms kernel debounce on the door.
  - `-p [-i ms]`, polling: no edge detection; reads the levels every 1–10000 ms (default 10) and logs only changes, tagged `polled`. Timestamps are when a change was observed, not when it happened. Short changes between samples can be missed. The door uses a 50 ms software debounce, so its timestamps include the confirmation wait. Each session's `mode` line in the log records the mode and interval.
- `sensortest -t` (opt-in) times how fast `beam_lo` changes are noticed in either mode; `timing.c` holds the pure-C pairing rules and `latency.sh` runs the C3 tests. C3 is done (2026-12-06): `EVALUATION.md`, `evidence/c3-mechanism-b-20261206.md`.
- C4 live door debounce test is done (2026-12-06): `EVALUATION.md`, `evidence/c4-door-debounce-20261206.md`. The exact delay from the switch change to the kernel's filtered timestamp is unmeasured.
- Both modes passed basic live manual bench tests on the Pi (all three sensors, clean Ctrl+C stop): `evidence/mechb-bench-tests-2026-11-15.md`. These are not accuracy or latency measurements. Real sample lines for M3 are in `evidence/m3-sensor-events.log`. The full historical `events.log` from the 2026-10-27/28 bench runs (one more session than the M3 file) is preserved unchanged in `evidence/sensortest-events-2026-10-27-to-28.log`, with a note. It is historical sensor-test data, not classification or performance evidence.
- `src/classifier/` (Cole, started 2026-12-01): pure-C activity classifier with no GPIO, I/O, clock, or IPC calls. It takes sensor state changes (`cls_feed`) and periodic time updates (`cls_tick`), groups beam activity into episodes, and labels each one `human-sized`, `pet-sized`, `brief`, or `uncertain`. The door only adds context (open, closed, or unknown). The rules are **proposed**, not established design, and all three thresholds are configurable initial values, kept unchanged after the C2 pilot: 1000 ms quiet window, 30 ms minimum block, 30 s maximum episode. C2 doorway trials (2026-12-06; pet passes used a hand as a stand-in): 27 of 30 correct (`EVALUATION.md`). The rules and the caller's timestamp-ordering contract are documented in `classifier.h`. Unit tests use only hand-written **SYNTHETIC** sequences, so they prove the logic does what the rules say, not that it is accurate in a doorway.
- `src/common/msg.h` and `src/hub/` (started 2026-12-03 on the `integration` branch): the fixed 64-byte worker→hub message, and `order.c`, the pure-C Mechanism E ordering module the hub uses. It has no GPIO, socket, process, clock, or file calls, and no allocation. It takes worker messages, lifecycle notices (started, exited), and supplied times; orders readings by each worker's exclusive `safe_ns` watermark; feeds the existing classifier; and reports applied inputs, episodes, timing faults, invalidations, discards, and failures through a callback. The policy is in `DESIGN.md` section 2. Its unit tests use only **SYNTHETIC** sequences. `hub.c` (2026-12-03) is the first runnable hub: `hub [-w worker] [-l log] [-P ms] [-R secs] [-S KiB]` starts one worker per sensor on its own socketpair, feeds messages and exits to `order.c`, kills workers the module declares failed, reaps children, and writes a timestamped log (`hub.log` by default, mode 0600, gitignored). **Restart (J1, Jonah, 2026-12-06):** `supervise()` replaces a failed worker once the old one is reaped (SIGKILL if it is still running 3 s after failing, since it holds the GPIO line), after a backoff of 0.5 s doubling to 30 s (back to 0.5 s once a worker ran 60 s), with the next `gen` and a fresh socketpair; no restarts once a stop is requested. Log lines: `restart-scheduled ... backoff=`, `restarted <sensor> gen=N->N+1 pid= restarts=`, and `restarts=` in `hub stop`. **Health reports (J2, Jonah, 2026-12-06):** 5 s after start, every `-R` seconds (1 to 3600, default 900), and once before shutdown: a `health hub` line (uptime, RSS and CPU from `/proc`, workers up, restarts, episodes per label, ordering counters) and one `health <sensor>` line per worker (up/down, gen, pid, restart count, progress age, RSS, CPU, readings, edges, lost, resyncs). Unreadable `/proc` values are logged as `?`. **Errors and retention (J3, Jonah, 2026-12-06):** `worker-exec-failed ... cannot run worker program <path>: <errno text>` (plus one stderr line) instead of a bare `status=127`; `worker-error ... code=N [fatal]: GPIOn <meaning>`; `hello-mismatch` when a HELLO's pid or GPIO is not what the hub started (protocol error, worker dropped); `-P` must be 1–1500 ms; a non-fatal error repeated within 1 s is logged once, then as `repeated N more times in the last Nms`. Health reports include `disk_free=`, plus a `low-disk` line below `-F` MB (default 200). The log rotates at `-S` KiB (default 16384) to the first free `hub.log.N` via `link()` (never overwrites), and the hub never deletes a log; policy in `DESIGN.md` section 4.
- `src/sensord/` (started 2026-12-03 on `integration`): `sensord`, one worker program run once per sensor (`sensord <beam_lo|beam_hi|door> <gen>`, hub socket on fd 3). It requests only its own line (same bias and debounce as sensortest), and sends HELLO, INITIAL (read-window startup, or unknown), EDGE/RESYNC readings with original kernel timestamps, PROGRESS (after each batch and at least every 200 ms), ERROR, and BYE. Sends go through a bounded non-blocking outbox. It exits on hub hang-up, or after 5 s with nothing sendable. GPIO access is behind `line.h`: `line_gpiod.c` is real; `line_fake.c` is **SIMULATED** input, linked only into the test build `sensord-sim`. `sensord-recv` is a bench stand-in for the hub's side of one worker: it prints messages and checks them with `order.c`. It is not the hub.
- Not done yet (each is a task in the `DESIGN.md` section 9 roadmap): the RESYNC timing-fault question (`DESIGN.md` J3 status; the soak showed it causes most restarts) and real unplug fault tests.
- 48-hour soak done (Cole, 2026-12-06 to 12-08, mounted Pi, live sensors): `evidence/soak-20261206-210244/` (raw, unchanged) and `EVALUATION.md` (recovery result, CPU and memory graphs). `tools/soakplot/soakplot.py` (Python, interface layer) draws the graphs from the `health` lines of a hub log.
- Test status (2026-12-06, on Jonah's Pi): `make test` and `make asan` pass in `src/classifier`, `src/hub`, and `src/sensord` (SYNTHETIC and SIMULATED), including the J1 restart, J2 health-report, and J3 error and rotation tests in `src/hub/test_hub.c`. The hand-operated bench checks are integration evidence only, not proof of doorway accuracy or long-term reliability.
- Hub bench checks (2026-12-03, live, hand-operated, not mounted accuracy trials): `evidence/hub-bench-2026-12-03.md`. One lower-beam block gave `pet-sized`, one both-beam block gave `human-sized`, and door open/close readings were logged; all workers stopped cleanly. Two earlier launches failed with worker exit status 127 until `src/sensord` was rebuilt (cause not confirmed).
- J1 live checks (2026-12-06, Jonah's Pi, sensors hand-held, not mounted): `evidence/hub-j1-restart-2026-12-06.md`, `evidence/hub-j1-live-session-2026-12-06.md`. `kill -9` of the beam_hi worker: detected within 1 ms, sensor unavailable, gen 2 started after the 0.5 s backoff, first reading 0.53 s and 0.64 s after the kill in two runs; beam_lo and door kept their workers; Ctrl+C shutdown started no restart.
- J2 live runs (2026-12-06, Jonah's portable Pi, beams loose): `evidence/hub-j2-health-2026-12-06.md`. 4 h 53 min with 15-minute reports: RSS unchanged in all 21 reports (hub 1600 kB), no restarts or faults, orderly stop. A short run caught a beam_lo edge flood in which the queue overflow dropped the healthy door and beam_hi workers (open question for the soak).
- J3 live checks (2026-12-06, Jonah's Pi, scripted): `evidence/hub-j3-live-2026-12-06/`. Missing worker, GPIO22 held busy by `gpiomon`, and bad `-P` each give one readable line; rotation with a 2 KiB limit kept all 72 lines once and in order across 7 files, all 0600; `disk_free` matched `df` and `low-disk` fired below `-F`.

Build and test (needs libgpiod v2 headers; `make test` needs the `gpiod` tools and runs on the Pi):

```
cd tools/sensortest
make          # build ./sensortest (Ctrl+C to stop)
make asan     # build ./sensortest-asan (ASan + UBSan)
make test     # reject bad options; for edge and polling modes, check applied line settings via gpioinfo, clean ASan exit, and a complete session in a temp log
./sensortest [logfile]               # edge-event mode
./sensortest -p [-i ms] [logfile]    # polling mode
./sensortest -t [-p [-i ms]] new.csv # timing test of beam_lo, edge or polling
```

Classifier (pure C, builds anywhere, no libgpiod needed):

```
cd src/classifier
make test     # build and run the SYNTHETIC-sequence unit tests
make asan     # same tests under ASan + UBSan
```

If `pkg-config` is not installed, the `sensord` and `sensortest` Makefiles fall back to `-lgpiod` (J4; before, the worker silently got no link flags and failed to link).

Hub (pure C, builds anywhere; compiles `../classifier/classifier.c` in; the tests build SIMULATED workers in `../sensord`). The live hub runs the **real** worker, so build both (the real worker needs libgpiod v2); without `../sensord/sensord` every worker exits with status 127:

```
make -C src/sensord sensord   # real worker ./sensord
cd src/hub
make          # ./hub and the ordering tests
make test     # SYNTHETIC ordering tests + hub tests with SIMULATED workers
make asan     # same under ASan + UBSan
./hub -w ../sensord/sensord -l hub.log   # live, needs GPIO17/22/27 free; Ctrl+C to stop
```

Sensor worker (`make test`/`make asan` run anywhere on Linux; `make` and `make hwtest` need libgpiod v2, and `make hwtest` needs the Pi with GPIO17/22/27 free):

```
cd src/sensord
make          # ./sensord and ./sensord-recv
make test     # SIMULATED: real worker process + socket, fake GPIO input
make asan     # same under ASan + UBSan
make hwtest   # ACTUAL hardware smoke test: line settings, INITIAL, PROGRESS, clean stop
./sensord-recv beam_lo   # watch one real sensor (Ctrl+C to stop)
```

## Architecture / Ownership

History (not a proposal; the commit log is the record): Cole wrote `tools/` (sensor monitoring, Mechanism B) and the first version of `src/classifier/` (merged to `main` in PR #3), and started `src/common/msg.h`, `src/hub/`, and `src/sensord/` (Mechanism E) with Claude on 2026-12-03. Do not rewrite contribution history.

**Revised split for the remaining work: proposed 2026-12-03, Cole supports it, Jonah has not confirmed it.** Do not treat ownership as a blocker. Details and task IDs are in `DESIGN.md` sections 7 and 9.

- **Cole:** mounting and alignment (C1); labeled doorway trials, classifier tuning, and accuracy evaluation (C2); the interrupt-vs-polling CPU and timing comparison (C3); quantitative door debounce testing (C4).
- **Jonah:** automatic worker restart (J1, his proposed first milestone: replace one failed worker while the other two keep running); periodic health reports with liveness, memory/CPU, and event totals (J2); useful startup errors and log retention that keeps required evidence (J3); the top-level `Makefile` and `README.md` (J4).
- **Both:** reviews, real fault tests, the fixed-build 48-hour run, `EVALUATION.md`, and the demo. **Each:** their own transcripts, `PROMPTLOG.md`, `REFLECTION.md`, and preparing to defend and modify their own code.

The **required** deliverables are the ones under "Required repo artifacts" above (the top-level `Makefile` and `README.md` exist since J4, 2026-12-07). Separately, Appendix B of the spec only **suggests** these build targets: `make`, `make test`, `make asan`, `make memcheck`, `make soakcheck`, and `make deploy PI=pi@<host>`, plus an ownership map by source directory. The top-level `Makefile` (J4) has `make`, `make test`, `make asan`, `make hwtest`, `make run`, and `make clean`, each running the component Makefiles in `tools/sensortest`, `src/classifier`, `src/hub`, and `src/sensord`; `make memcheck`, `make soakcheck`, and `make deploy` are not implemented.
