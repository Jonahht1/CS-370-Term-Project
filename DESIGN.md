# CS 370 Term Project - Design Document

## What changed since M2

- We moved from bench testing to mounted doorway trials. The classifier got 27 of 30 labeled trials correct, using hand passes to represent pet-sized activity.
- We built the monitor around one worker per sensor and a hub that orders readings, classifies activity, and restarts failed workers. We added periodic health reports so we could track CPU and memory during the soak.
- The soak showed how two problems played out during normal use. the lower beam could slip out of alignment and trigger false pet-sized episodes, and lost-edge recovery could restart a worker and invalidate earlier results. We adjusted the mount during the run and documented the restart behavior in `EVALUATION.md`.

## 1. System Architecture

Our project is a privacy-friendly room monitor built with a Raspberry Pi 5, two infrared break-beam sensors, and a magnetic reed switch. The purpose is to detect activity at a doorway and eventually distinguish between human-sized and pet-sized activity without using cameras or microphones.

The two break-beam sensors are mounted vertically, one above the other. The lower sensor, `beam_lo`, is connected to GPIO17, and the upper sensor, `beam_hi`, is connected to GPIO22. The magnetic reed switch (`door`) uses GPIO27 to detect whether the door is open or closed.

There are two separate programs that read the sensors. They cannot run at the same time, because both request the same GPIO lines.

- **The monitor (`src/hub/` and `src/sensord/`)** is the main system. Three sensor worker processes each watch one sensor and send readings to a central hub process. The hub puts the readings in time order, runs the classifier, and writes the log. This is Mechanism E (Section 2).
- **`sensortest` (`tools/sensortest/`)** is a single-process tool that logs raw sensor changes. We keep it as a diagnostic tool and as the program for the Mechanism B comparison of edge events vs. polling.

### Architecture Diagram: the monitor (hub and workers)

```text
 PHYSICAL SENSORS            beam_lo GPIO17    beam_hi GPIO22    door GPIO27
                                   |                 |                 |
 RASPBERRY PI 5                    v                 v                 v
    Linux GPIO subsystem (kernel edge detection + timestamps), via libgpiod v2
                                   |                 |                 |
                                   v                 v                 v
                               sensord           sensord           sensord
                               (worker)          (worker)          (worker)
                                   |                 |                 |
                                   +------ one socketpair each --------+
                                   |  64-byte messages: readings with
                                   v  original timestamps + progress
                       hub (one process, one poll() loop)
                         order.c: puts readings in time order
                         classifier.c: groups beam activity into episodes
                                   |
                                   | 1 line per reading, episode, or event;
                                   v fsync() once per loop pass
                               hub.log  ->  microSD storage
```

### Architecture Diagram: sensortest (diagnostic and Mechanism B tool)

```text
 PHYSICAL SENSORS
 beam_lo  lower beam   GPIO17 --+
 beam_hi  upper beam   GPIO22 --+
 door     reed switch  GPIO27 --+
                                | level changes, variable rate
                                | (no fixed sampling rate)
 RASPBERRY PI 5                 v
    Linux GPIO subsystem (kernel edge detection + timestamps)
                                |
                                | edge events, variable rate
                                v
                           libgpiod v2
                                |
                                | poll() wakeups, variable rate
                                v
            sensortest.c (one C process, one thread)
                timestamps and formats each event
                                |
                   +------------+------------+
                   | 1 line/event            | 1 line/event
                   v                         v
            Terminal output             events.log
                                             |
                                             | fsync() once per event batch
                                             v
                                      microSD storage
```

### Data Flow

Each sensor's output is either HIGH or LOW, and the Pi sees an edge event whenever that level changes. For the beams, HIGH means clear and LOW means blocked. For the door, HIGH means open and LOW means closed. The two break-beam receivers go through external voltage dividers to keep their signals safe for the Pi's GPIO pins, so their internal GPIO pull resistors are disabled. The reed switch uses an internal pull-up resistor and 50 ms of debouncing.

Our software is written in C17 and uses libgpiod v2 to receive rising and falling edge events from the Linux kernel. The program uses `poll()` to wait for events rather than continuously checking GPIO values. Each edge event has a kernel-generated monotonic timestamp.

In `sensortest`, one process and one thread handle all three sensors. It prints each event to the terminal and appends it to `events.log`. Each line has a timestamp, the sensor name, the GPIO number, and the new state. The log also records the starting state of each sensor and when the program starts and stops.

In the monitor, each sensor has its own worker process (`sensord`), and the hub combines them. The hub logs every reading with its original kernel timestamp, every episode the classifier reports, and every worker start, failure, and exit (Section 2, Mechanism E).

**Current status (2026-12-06):**

- **Working now:** all three sensors are installed at the doorway (C1). `sensortest` logs them in edge-event mode or polling mode (Mechanism B). The monitor runs end to end: the hub starts three workers, receives and orders their readings, runs the classifier on them, logs the results, detects a failed worker, keeps classifying with the other sensors, restarts the failed worker with backoff (J1), writes periodic health reports (J2), names the cause of startup and GPIO errors and rotates its log (J3), and shuts down cleanly on Ctrl+C or SIGTERM.
- **Evidence so far:** automated tests (classifier and ordering logic on SYNTHETIC sequences; worker and hub processes with SIMULATED sensor input; a short hardware smoke test of the worker), and hand-operated bench checks with the real sensors (`evidence/mechb-bench-tests-2026-11-15.md`, `evidence/hub-bench-2026-12-03.md`), live `kill -9` restart checks (`evidence/hub-j1-restart-2026-12-06.md`, `evidence/hub-j1-live-session-2026-12-06.md`), and a 4 h 53 min live run with health reports (`evidence/hub-j2-health-2026-12-06.md`). These show that the pieces connect and behave as designed. The mounted doorway trials (C2) labeled 27 of 30 passes correctly (`EVALUATION.md`). 48-hour reliability is not shown yet (the longest run so far is 4 h 53 min).
- **Not done yet:** the 48-hour run. The top-level build and `README.md` exist (J4). Section 9 is the roadmap for all remaining work.

### Activity Classification (first version, rules proposed)

The classifier is pure C with no GPIO, file, clock, or IPC calls. The caller passes in each sensor state change with its monotonic timestamp, plus periodic time updates. That lets us test it on exact synthetic sequences, and the hub now feeds it live readings from the sensor workers (through `src/hub/order.c`). The rules below are our current proposal, not settled design. All timing values are configurable. They began as guesses, and we kept them after the C2 pilot; the scored trials were 27 of 30 correct (`EVALUATION.md`).

- An **episode** starts when a beam becomes blocked. It ends when both beams have been clear for a quiet window (1000 ms). We only label it at the end, so a lower-beam block is never called pet-sized while an upper-beam block could still follow.
- **Human-sized:** both beams were blocked at the same time for at least 30 ms. **Pet-sized:** the lower beam was blocked for at least 30 ms and the upper beam never blocked. **Brief:** neither beam was blocked for 30 ms. We report these instead of assuming they are noise. **Uncertain:** anything else, including both beams blocked one after the other but never together.
- The beams only tell us size. They do not tell us which direction someone went.
- The **door** is context only: each episode records whether the door was open, closed, or unknown during it. An open door does not hold an episode open, so many episodes can happen while the door stays open.
- An episode with a beam still blocked after 30 s **times out** as uncertain, and that beam is ignored until it clears. If a beam is **unavailable**, or was already blocked when we first saw it, the episodes during that time are marked degraded and labeled uncertain, but they are still recorded.

## 2. Operating System Mechanisms

Our project uses two operating system mechanisms: interrupt-driven sensor input (Mechanism B) and a multi-process architecture with fault recovery (Mechanism E). These mechanisms will help the room monitor respond to sensor activity and keep running reliably if part of the system fails.

### Mechanism B: Interrupt-Driven Input

Our first mechanism uses Linux GPIO edge detection to monitor the sensors without having to constantly check their states.

The C program uses libgpiod to configure the GPIO pins and receive rising and falling edge events. It uses `poll()` to wait for the kernel to report events, instead of repeatedly reading each sensor in a loop. The kernel also provides timestamps that let us compare when the two break-beam sensors were interrupted.

This mechanism is useful because our sensors only need attention when their states change. Checking them continuously would use more CPU than needed, and checking too slowly could miss short interruptions.

**Status:** Edge-event monitoring is implemented and tested for all three sensors. A polling version is now implemented as an option in the same program (`sensortest -p [-i ms]`, default interval 10 ms). It requests no edge detection, reads the sensor levels at each interval, and logs only changes. Polling timestamps show when a change was observed, not when it happened, and changes shorter than the interval can be missed. Because kernel debounce only applies to edges, polling mode uses a 50 ms software debounce for the door, so door timestamps also include that confirmation wait. Both modes passed basic live manual bench tests with all three sensors (`evidence/mechb-bench-tests-2026-11-15.md`). Those tests were not accuracy or latency measurements. The CPU and latency comparison is done (C3, 2026-12-06): see `EVALUATION.md`. The live door debounce test is also done (C4, 2026-12-06); the exact delay from the physical switch change to the kernel's filtered timestamp remains unmeasured.

### Mechanism E: Multi-Process Architecture (implemented with automatic restart and health reports)

**Status (2026-12-06):** the first version runs, and automatic worker restart (J1) and periodic health reports (J2) are implemented and tested. Everything below this status note is the full design; where the code does not do something yet, it is marked **planned**.

Implemented and tested:

- **Message format** (`src/common/msg.h`): one fixed 64-byte message type.
- **Sensor worker** `sensord` (`src/sensord/sensord.c`): one program, run once per sensor. It watches only its own GPIO line and sends readings with the kernel's original timestamps, progress promises, errors, and an orderly goodbye.
- **Ordering module** (`src/hub/order.c`): pure C, no I/O. It orders the three workers' readings, feeds the classifier, detects broken promises (timing faults), and decides when a worker has failed. It accepts a restarted worker (a new generation number) and is unit-tested for that; the hub uses it to restart failed workers.
- **Hub process** (`src/hub/hub.c`): starts the three workers, each on its own close-on-exec socketpair; receives their messages; passes messages, socket end-of-file, and exit statuses to the ordering module; kills a worker when the module asks; collects (reaps) every exited child; and is the only process that writes a log (`hub.log`). The log records readings with their original timestamps and receive times, episodes, timing faults, invalidations, discards, worker errors, failures, and exits. On Ctrl+C or SIGTERM it stops every worker, waits for them (SIGKILL after 3 s), finishes classification, and writes a `hub stop` summary with event totals. **Restart (J1):** `supervise()` runs once per loop pass and never sleeps; once a failed worker has been reaped (SIGKILL if it is still running 3 s after failing) it schedules a replacement after a backoff (0.5 s, doubling to 30 s, back to 0.5 s after 60 s of running) and starts the next `gen` on a fresh socketpair. A `socketpair` or `fork` failure, or a start the ordering module refuses, is retried the same way. No restarts once a stop is requested. **Health reports (J2):** 5 s after start, then every `-R` seconds (1 to 3600, default 900), and once more before shutdown, the hub logs a `health hub` line (uptime, RSS and CPU time from `/proc`, workers up, total restarts, episodes per label and degraded, and the ordering counters) and one `health <sensor>` line per worker (up or down, gen, pid, restart count, age of its last `PROGRESS`, RSS, CPU, readings, and the worker's edges, lost edges, and resyncs, summed across restarts). If a `/proc` file cannot be read (for example, the worker just exited), the value is logged as `?`. **Startup errors and retention (J3):** a worker program that cannot be run is logged with the `exec` error (the child sends `errno` back on a close-on-exec pipe), plus one line on stderr; worker `ERROR` codes are logged with their meaning and GPIO; a `HELLO` whose pid or GPIO is not what the hub started is logged (`hello-mismatch`) and treated as a protocol error; `-P` (1 to 1500 ms), `-S`, and `-F` are checked before anything starts; a non-fatal error repeated within 1 s is logged once in full and then as one `repeated N more times` line per second; and the log rotates at a size limit, with free disk space in every health report (Section 4).
- **Tests:** SYNTHETIC ordering tests (`src/hub/test_order.c`); SIMULATED-worker hub tests (`src/hub/test_hub.c`: normal flow and shutdown; one worker killed and replaced while the others continue, with a degraded episode in the gap and a clean one after recovery; a stalled worker killed and replaced; a malformed message; a worker program that cannot start, retried at 0.5/1/2 s, with SIGTERM during the wait starting nothing; health reports every second whose counts match the injected events, including the new pid, gen, and restart count after a kill; bad `-R` values rejected); SIMULATED worker tests (`src/sensord/test_sensord.c`); and a hardware smoke test of the real workers (`src/sensord/hwtest.sh`, run on the Pi with `make hwtest`). The SYNTHETIC and SIMULATED suites pass with `make test` and `make asan` in `src/classifier`, `src/hub`, and `src/sensord` (rechecked on the Pi 2026-12-06).
- **Bench checks:** hand-operated runs on the Pi with the real workers and sensors (`evidence/hub-bench-2026-12-03.md`): one lower-beam block gave `pet-sized`, one both-beam block gave `human-sized`, door changes were logged, and every worker stopped cleanly. This is integration evidence, not doorway accuracy (the beams were not mounted yet) and not long-term reliability.
- **Live restart checks (2026-12-06):** `evidence/hub-j1-restart-2026-12-06.md`, `evidence/hub-j1-live-session-2026-12-06.md`. `kill -9` of the live beam_hi worker: failure detected within 1 ms, sensor marked unavailable, gen 2 started after the 0.5 s backoff, and its first reading arrived 0.53 s and 0.64 s after the kill in two runs, while beam_lo and door kept their workers.

**48-hour run done** (Cole, 2026-12-06 to 12-08, 48 h 55 min, orderly stop; `EVALUATION.md`, `evidence/soak-20261206-210244/`): memory flat, CPU under 0.03% of one core. It confirmed the RESYNC timing fault on real sensors: 12 of its 13 restarts. **Not implemented yet (see Section 9):** a decision on the RESYNC timing fault (J3 status). The top-level build is in place (J4).

`sensortest` stays as our diagnostic and Mechanism B comparison tool. Ownership of the remaining work is a proposal (Section 7).

**Change since M2:** M2 described a separate supervisor process. In this design the central hub supervises the workers itself, because it is their parent and is the first to notice when one dies.

#### Processes

```text
                 hub  (parent: supervisor, ordering, classifier, only log writer)
   fork + exec    |   one socketpair(AF_UNIX, SOCK_SEQPACKET) per worker
        +---------+---------+
        |         |         |
     sensord   sensord   sensord      one program, started as
     beam_lo   beam_hi   door         `sensord <sensor> <gen>`
```

- **`sensord`** (one program, three copies). Each copy requests only its own GPIO line, in edge-event mode, with the same bias and debounce settings as sensortest. It sends messages to the hub and writes nothing to disk.
- **`hub`** starts the three workers and is the only process that writes logs. It runs a single `poll()` loop with no threads and no shared memory. It puts readings in order, feeds them to the existing classifier (`cls_feed` / `cls_tick`), detects any worker that fails, and restarts it with backoff (J1).
- `sensortest` and the hub cannot run at the same time, because they request the same GPIO lines.

#### Channel and file descriptors

- Each worker gets its own `socketpair(AF_UNIX, SOCK_SEQPACKET)`. The channel has no address and no network stack, so it is local only. SEQPACKET keeps message boundaries and delivers each worker's messages in the order they were sent. The communication is one-way: workers send and the hub only receives.
- Every descriptor the hub opens, including all sockets and the log, is created close-on-exec (`SOCK_CLOEXEC`, `O_CLOEXEC`). In the child, the worker's own end is `dup2`'d to fd 3, which clears close-on-exec for that one descriptor, and then the child calls `exec`. So a worker keeps only its own socket. It never holds the hub's end, another worker's socket, or the log. This matters because if a worker inherited another worker's socket, that socket would stay open after its real owner died, and the hub would never see the end-of-file that signals the death. The hub closes its copy of the child's end right after `fork`.
- Each restart creates a new socketpair (`start_worker` in `hub.c`, called by `supervise()`), so a dead worker's leftover messages can never arrive on its replacement's channel.

#### Messages

Every message is the same fixed 64-byte struct (`src/common/msg.h`) and carries `version`, `type`, `sensor`, `gen`, `seq`, and `safe_ns`. The program checks the size and layout at compile time, and the hub rejects messages with the wrong version. A worker sends `HELLO` first, then its `INITIAL` reading, and only then anything else (`ERROR` and `BYE` are allowed any time after `HELLO`).

| Type | Extra fields | When it is sent |
|---|---|---|
| `HELLO` | pid, GPIO, debounce setting | First message from each worker. The hub checks that the sensor, gen, and GPIO match what it started. |
| `READING` | `t_event_ns`, `state` (inactive / active / unknown), `kind` (`INITIAL`, `EDGE`, `RESYNC`), kernel line seqno | Startup state, each state change, and resynchronization |
| `PROGRESS` | health counters (edges, readings, lost edges, resyncs) | On a schedule (see below), during activity as well as quiet periods |
| `ERROR` | code, `fatal` | GPIO problems (fatal: chip open, line request, read) and notices (not fatal: unstable startup, lost events). A worker exits after a fatal error. |
| `BYE` | none | Orderly exit after SIGTERM, which separates a clean shutdown from a crash |

- **Sensor identity:** the hub already knows which sensor each socket belongs to. Any message whose `sensor` field does not match that socket is a protocol error.
- **Restart identity:** `gen` is assigned by the hub, starts at 1, and goes up by 1 every time that sensor's worker is started. The hub logs `gen` together with the worker's pid.
- **Sequence numbers:** `seq` is 0 on `HELLO` and goes up by 1 on every message for each (sensor, gen) pair. A repeated or missing seq, a bad version, a wrong sensor, a message out of the order above, a `safe_ns` that goes backwards, or a `safe_ns` or `t_event` later than the hub's receive time (a message cannot describe the future) counts as a protocol error. The hub handles it as a worker failure. A message from a worker instance that has already failed or been replaced is **stale**: it is logged as discarded and changes nothing. It is not a new failure.

#### What each timestamp means

All times are CLOCK_MONOTONIC nanoseconds, which every process on the Pi shares. Wall-clock time appears only in log lines, for people to read, and is never used for ordering.

- **`t_event_ns`** is the original time of the state change, and nothing ever rewrites it.
  - **Beam edge:** the kernel's edge timestamp.
  - **Door edge:** the kernel's timestamp for a debounced edge. *Assumed, not verified:* it marks when the 50 ms debounce confirmed the change, so it is at least 50 ms after the physical change (see Assumptions below).
  - **`INITIAL` and `RESYNC` readings:** the worker's clock reading right after it read the level (`T2`, see Startup).
- **`safe_ns` (exact boundary):** a worker's message carrying `safe_ns = S` means that every reading from this worker with `t_event < S` was sent **before** this message. Equivalently, every reading it sends from now on has `t_event ≥ S`. The boundary is **exclusive**: a reading at exactly `S` may still be in transit. `safe_ns` never decreases. A `READING` message repeats the worker's previous `S`. Only `PROGRESS` advances it.
- **Hub receive time:** recorded in the log next to each reading, so we can measure delays. It is never fed to the classifier.

#### Worker rules

- **Computing `S`:** the worker drains its edge-event queue. It then reads the clock (`T_check`) and confirms the queue is empty, either with a zero-timeout `poll()` or because a blocking `poll()` returned 0. Then `S = T_check − Q`. Here `Q` is a configurable margin (default 10 ms) for the **assumption** that the kernel makes an edge readable within `Q` of its timestamp. If the kernel is ever slower than that, the hub detects it as a timing fault (below). The margin does not hide it. After reading edges, the worker may also use `S = last edge time + 1`, because one line's events are queued in time order. That bound needs no margin and lets `S` advance while a sensor is changing continuously. If that ordering ever fails, the hub also sees it as a timing fault, because timestamps are never changed.
- **Progress schedule:** the worker sends a `PROGRESS` after every drained batch that contained readings, and in any case at least every `P` (default 200 ms). It checks the `P` deadline after every batch, not only when `poll()` times out, so a sensor that is changing continuously still sends progress and health.
- **Startup (and restart):**
  1. Request the line with edge detection. Read `T1`, read the level `v`, read `T2`.
  2. Wait until the clock reaches `T2 + Q`, then drain the queued edges.
  3. Edges with `ts < T1` happened before the read, so `v` already includes them; discard them. If any edge has `T1 ≤ ts ≤ T2`, the sensor changed while we were reading and `v` cannot be trusted. Discard those edges and start again from step 1, up to 3 tries.
  4. If the read window was clean, send `INITIAL v` with `t_event = T2`. Edges with `ts > T2` (at most 16) follow as normal `EDGE` readings. More than 16, or a queue that is still busy after 8 batches, counts as a disturbed window.
  5. If all 3 tries were disturbed, send `INITIAL unknown` at the last `T2`. The direction of the next edge establishes the state from that edge's timestamp onward. The classifier treats unknown→blocked as held (ignored until clear), so a block that was already in progress is never measured from the wrong start.
- **Edges and resynchronization:** an edge produces a `READING` only when it changes the state. If the kernel's per-line seqno skips a number (lost edges), or an edge's direction matches the current state (an opposite edge must have been missed), the worker sends `RESYNC unknown` at the timestamp `L` of the last good edge. It then sends the new edge's state at its own timestamp. `L` is the truth, even when it is older than a promise already sent, so the hub's timing-fault rule handles it. In practice `L` is almost always behind the worker's last promise, so lost edges usually become a hub timing fault and often a restart. A non-fatal `ERROR` (events lost) goes with each resync. If the state is already unknown, there is nothing to resync: the next edge simply establishes it. The first edge the worker sees sets the seqno baseline, because the kernel's starting seqno has not been verified on the Pi 5. Edges lost before that first one cannot be detected.
- **Bounded, non-blocking sends:** the worker's socket is non-blocking (`MSG_DONTWAIT | MSG_NOSIGNAL`), and messages go through a small outbox (64 messages).
  - If a send would block, the message waits in the outbox, and the worker also waits for `POLLOUT`.
  - A newer `PROGRESS` replaces an unsent older one **only if it is the last message in the outbox**. If readings are queued after it, replacing it would promise past readings not yet sent, so a new `PROGRESS` is appended instead.
  - While the outbox is full, the worker stops reading edges and does not advance `S`. The kernel keeps queueing edges meanwhile, and if its queue overflows, the seqno gap triggers a resync.
  - If the hub closes its end (`EPIPE` on a send, or a hang-up reported by `poll`), the worker exits at once. If the hub is alive but no send succeeds for 5 s, the worker assumes it is stuck. Either way it exits and releases its GPIO line.
  - Exit status: 0 orderly (`BYE` sent), 1 sensor error (fatal `ERROR` sent), 2 usage or setup error (for example, fd 3 is not a SEQPACKET socket), 3 hub gone or stuck.

#### Hub ordering rules

- **Frontier and watermark:** for each live worker, the frontier `F[s]` is the latest `safe_ns` the hub has received from it. The watermark is `W = min F[s]` over the live workers. If no worker is live, nothing can be in transit, so `W` is the hub's own clock reading.
- **Feeding:** the hub holds readings in a pending queue. Each time `W` grows, it feeds every pending entry with `t < W` to `cls_feed` and then calls `cls_tick(W)`. It never ticks with its own clock while a worker is live. The boundary is strict (`t < W`), so by the time a time `t` is fed, **every** live worker has proven that it has sent all of its readings at `t`. The classifier already treats an event at exactly an episode's deadline as after that episode, so a later reading at `t = W` stays consistent with `cls_tick(W)`.
- **Equal times:** pending entries are fed in the order `(t, origin, sensor, gen, seq)`. Origin is 0 for a worker reading and 1 for a hub-generated `unknown` after a failure. The hub never generates a known state. Sensor order is `beam_lo`, `beam_hi`, `door`. Equal-time feeds are therefore deterministic, and so are replays from the log.
- **Classifier time:** `T_c` is the last time the hub passed to the classifier. It never goes backwards.
- **Timing faults:** a reading is *late* if its `t_event` is below that worker's last `safe_ns`, or below its previous reading's time. The hub logs it with its **original** timestamp and receive time, and counts it. It never changes the timestamp.
  - If `t_event ≥ T_c`, nothing at or after `t_event` has been fed yet. The reading is queued and fed in order, and no result changes. The fault is still logged, because it suggests `Q` is too small.
  - If `t_event < T_c`, the classifier has already moved past it and the reading cannot be fed.
    1. The worker broke its promise, so its stream is no longer trusted. It is handled as a **dropped** failure (below): the late reading and the worker's other unfed readings are discarded and logged with their original timestamps, and the sensor becomes `unknown` at `T_c`. The open episode, if any, becomes degraded and is labeled uncertain. The late reading's state is never applied, even at `T_c`, because a newer reading from that sensor may already have been fed. The hub restarts the worker (J1), and the sensor's next known state comes only from the new worker's fresh `INITIAL` reading.
    2. Each episode has a **decision time**: its quiet deadline (`end + quiet_ns`), or `end` for a timeout. Decision times never decrease from one episode to the next. If the last reported episode's decision time is `≥ t_event`, the hub appends one `INVALIDATE` record: every reported episode with decision time `≥ t_event`, up to the last episode id, is invalid, because it might have come out differently with the reading. The hub only needs to remember the last episode's id and decision time, not a history.
- **Bounded pending queue:** the queue holds 256 worker readings. Hub-generated `unknown` entries are not stored in it: each sensor has at most one pending `unknown` marker of its own.
  - It can only fill if one worker holds `W` back while the others keep sending, or a worker sends readings without `PROGRESS`.
  - On overflow, the hub drops the worker with the lowest frontier (the one holding `W` back, lowest sensor on a tie) as a **dropped** failure, and `W` advances. It repeats this until there is room or the sending worker itself has been dropped, in which case the arriving reading is discarded too. Dropping a worker removes all of its queued readings, so this ends after at most three drops.
- **Worker failure:** the hub detects a failed worker in four ways:
  - end-of-file on its socket, or `waitpid`;
  - a fatal `ERROR`;
  - a protocol error;
  - no `PROGRESS` for the stall timeout (default 3 s). The hub checks this only after it has drained every socket, so a hub slowed by a long `fsync` does not blame a worker. A stalled worker gets `SIGKILL`.

  Failures come in two kinds, and both remove the sensor from `W` and are logged with pid, gen, and reason:
  - **Kept** (end-of-file or `waitpid`, `BYE`, fatal `ERROR`, stall, startup timeout): the readings already received are still fed, and the sensor becomes `unknown` at `U = max(last safe_ns, last reading time)`.
  - **Dropped** (protocol error, a timing fault that affects results, queue overflow): the stream is not trusted, so its unfed readings are discarded and the sensor becomes `unknown` at `T_c`.

  If a sensor fails again before its earlier `unknown` marker has been fed, the marker stays where it is, and the newer worker's unfed readings, which all come after it, are discarded as superseded. The other sensors keep classifying, and episodes that overlap the gap are degraded and labeled uncertain. The hub never invents a sensor state during recovery. A failed sensor stays unknown until a new worker's `INITIAL` reading arrives.
- **Restart (J1; `supervise()` in `hub.c`, using `ord_worker_started()` in `order.c`):** the hub reaps the old process first, so its GPIO line is free. It waits a backoff (0.5 s, doubling up to 30 s, reset after 60 s of stable running), reads the clock (`T_fork`), and starts `gen + 1`. The sensor rejoins `W` immediately with `F[s] = T_fork`. Every frontier is a clock reading the hub has already received, so `T_c ≤ W ≤ T_fork`. The new worker's `INITIAL` is stamped after `T_fork`, so it can always be fed in order. If no `HELLO` and `INITIAL` arrive within the startup timeout (3 s), that counts as another failure.

#### Example sequences (times in ms, `Q` = 10)

These describe the full design. The ordering steps, including a restarted worker rejoining, are unit-tested in `src/hub/test_order.c`. Since J1 (2026-12-06) the running hub performs the restarts in examples 2 and 3 as well.

1. **Delayed message, equal times.** beam_lo sends `READING active t=1000`, then `PROGRESS S=1040`. beam_hi's last progress is `S=990`, and its `READING active t=1000` is still in transit. Door: `S=1100`. So `W = 990`, nothing is fed, and the hub calls `cls_tick(990)`. Then beam_hi's reading arrives, followed by `PROGRESS S=1045`. Now `W = 1040`, both readings at `t=1000` are fed, beam_lo first (same time, lower sensor index), and the hub calls `cls_tick(1040)`. If the hub had simply sorted whatever had arrived, it would have fed beam_lo's reading early, and beam_hi's would then have been rejected as going backwards in time.
2. **Late reading after the classifier advanced.** `T_c = 5000`. beam_lo, whose last promise was `S=4995`, sends `READING inactive t=4990` (for example, after a resync). Since 4990 < 5000, the hub logs a timing fault with t=4990 kept as is. It discards the reading, makes beam_lo `unknown@5000`, writes `INVALIDATE` for every episode with decision time ≥ 4990, and restarts beam_lo. beam_lo stays unknown until the new worker's `INITIAL`. If `T_c` had been 4980 instead, the reading would have been fed at 4990 and only the fault would be logged.
3. **Crash and restart.** beam_hi gen 2 sent `S=7000` and then `READING active t=7005`, and was killed with `kill -9` at about 7300. The hub sees end-of-file, queues `unknown@7005` after the real reading at 7005, and leaves beam_hi out of `W`. beam_lo and the door keep `W` moving. At about 7800, `T_fork = 7800` and gen 3 starts, so `W ≤ 7800`. Gen 3's read window is clean, and it sends `INITIAL active t=7812` and then `PROGRESS S=7815`. Because the beam is blocked coming from unknown, the classifier holds it until it clears, so the block that started before the restart is not measured wrongly.
4. **Change during the startup read.** `T1=2000.00`, the level reads clear, `T2=2000.04`, and a falling edge (blocked) has `ts=2000.02`, inside the window. The worker discards it and tries again: `T1=2000.10`, the level reads blocked, `T2=2000.13`, no edges in the window. It sends `INITIAL active t=2000.13`.
5. **Overflow.** beam_lo is chattering (misaligned) while the door worker hangs and stops sending progress. `W` is stuck at the door's frontier and the pending queue fills. The hub drops the door worker (lowest frontier), discards its unfed readings, and makes the door `unknown@T_c`. `W` advances and the queue drains. Beam episodes continue, with the door context unknown.

#### Settings and targets (configurable; to be measured, not guaranteed)

| Setting | Default | Notes |
|---|---|---|
| `P` progress interval | 200 ms | Lower means faster reports but more wakeups |
| `Q` queueing margin | 10 ms | An assumption. Every violation is logged as a timing fault. |
| Stall and startup timeout | 3 s | Too short risks killing a slow worker under load |
| Restart backoff | 0.5 s → 30 s | Reset after 60 s stable |
| Pending queue / outbox | 256 / 64 | Overflow behavior described above |

Targets we will measure and report: the delay from the last beam clearing to the episode being reported (aim: p95 within `quiet_ns + P + Q` plus 100 ms), the time from a crash to the hub detecting it and to the new `INITIAL` arriving (aim: under 10 s, Section 6), timing faults and lost edges over the 48-hour soak (aim: 0, all reported), and RSS and CPU per process.

#### Assumptions vs. verified behavior

- **Verified (one historical log only):** in `evidence/sensortest-events-2026-10-27-to-28.log`, every debounced door timestamp falls about 12–22 µs after a 4 ms boundary, and beam timestamps do not. That is consistent with door timestamps being taken by a timer after debounce rather than at the interrupt. It is not proof.
- **Assumed, to verify on the Pi 5 before relying on them:**
  - the kernel debounces the door in software and timestamps the event when it confirms the change;
  - reading the level of a debounced line returns the debounced value;
  - the kernel makes an edge readable within `Q`;
  - the kernel's edge buffer size, which determines when lost-edge resyncs happen.

  Each assumption has a detection path (timing faults, seqno gaps, direction checks). Until we have measured them, the door's timing skew is treated as unknown but at least 50 ms. The door only adds context, so this can only affect the door label of an episode whose boundary is within that skew of a door change.

#### Tradeoffs

- Results wait for proof instead of guessing. In normal running this adds roughly `P + Q` of reporting delay, and up to the stall timeout while a worker is hung.
- Progress messages cost about 5 wakeups per second per worker. That is one reason the Mechanism B CPU comparison stays in sensortest.
- The hub supervises the workers, but nothing supervises the hub. If the hub dies, each worker sees its socket hang up and exits (or, if the hub is alive but stuck, after 5 s with nothing sent). A system service manager could restart the hub. That is a possible addition, not part of this design.
- The ordering logic (frontiers, the pending queue, `W`, timing faults) is pure C with no I/O, like the classifier (`src/hub/order.c`). That way it can be unit-tested with labeled SYNTHETIC sequences, including the five examples above (`src/hub/test_order.c`).

## 3. Failure Modes and Recovery

There are several things that could go wrong with our room monitor. For each one, we want to know how we would recognize it, what the system should do, and what information would be available afterward.

"Now" means the code does it today. "Planned" means it is in the roadmap (Section 9).

| Failure | How We Detect It | Response | Log Evidence |
|---|---|---|---|
| Break-beam disconnected or misaligned | Now: none automatic; unexpected readings, then a physical check. (A beam stuck blocked does end its episode as `TIMED-OUT` after 30 s.) | Check wiring and alignment | Readings and episodes in `hub.log` |
| Reed switch stops working | Now: none automatic; the door reading does not change during testing | Keep classifying with the beams; check the switch | Last door reading in `hub.log` |
| Missed GPIO events | Now: the worker checks the kernel's per-line sequence numbers for gaps and repeated edge directions | Now: the worker sends a `RESYNC unknown` reading and a non-fatal `ERROR`; the hub logs both, and affected episodes are labeled uncertain | `worker-error ... code=5` and `resync` readings |
| Sensor worker crashes, exits, or hangs | Now: socket end-of-file, `waitpid`, fatal `ERROR`, protocol error, or no progress for 3 s (stall) | Now: SIGKILL if still running, reap it, mark that sensor `unknown`, keep classifying with the others, and restart it with backoff (0.5 s → 30 s) | `worker-failed`, `worker-exit` (exit status or signal), and `unavailable` lines with pid and gen, then `restart-scheduled ... backoff=` and `restarted <sensor> gen=N->N+1` |
| Worker program cannot start | Now: the child exits with status 127 | Now: logged as a failure and retried with backoff. Planned (J3): log the reason | `worker-exit ... status=127`; the `exec` error itself is not logged yet |
| Hub crashes | Workers see their socket hang up and exit, releasing their GPIO lines (if the hub is alive but stuck, they exit after 5 s with nothing sent) | Restart manually for now. Nothing supervises the hub (Section 2, Tradeoffs) | Missing `hub stop` line |
| Storage becomes full or fails | `write()` or `fsync()` reports an error | The hub stops its workers and exits with status 1 (sensortest also exits) | Error on the terminal; log may be incomplete |
| Raspberry Pi loses power | Monitoring stops unexpectedly | Restart after power returns and inspect the log | Missing `hub stop` line, or an incomplete last line |

### Current and Planned Recovery

Right now, both programs handle GPIO and file-writing errors and record when monitoring starts and stops. We've tested that `sensortest` exits with an error when saving data fails. The hub detects a failed worker in every way listed above (tested with SIMULATED workers: a killed worker, a malformed message, a worker program that cannot start) and keeps classifying with the remaining sensors, marking affected episodes as degraded and uncertain. It then restarts the failed worker with backoff (tested with SIMULATED workers: killed, stalled, unable to start). `kill -9` on a live worker was done on the Pi on 2026-12-06 (`evidence/hub-j1-restart-2026-12-06.md`, `evidence/hub-j1-live-session-2026-12-06.md`): detection, degraded running, and recovery are visible in the log.

Health reports (J2) make the state visible during a run, not only at `hub stop`: a 4 h 53 min live run (`evidence/hub-j2-health-2026-12-06.md`) showed every worker up and the RSS unchanged in all 21 reports, and a short run caught a beam_lo edge flood and the restarts it caused. Still to do (Section 9): the other real fault test on the Pi (unplugging a sensor).

## 4. Storage and Data Design

Our room monitor needs to save sensor activity so we can look back at it later, even after the program stops running. Both programs append to a log file on the Raspberry Pi's microSD card: `sensortest` writes `events.log`, and the hub writes `hub.log` (both names can be changed on the command line, and both default files are gitignored). Only the hub writes `hub.log`; the workers write nothing to disk.

The subsections below describe `events.log` first. The hub's log follows the same rules (append only, `write()` then `fsync()`, owner-only permissions), with these differences: each line starts with the wall-clock time and the hub's monotonic time; it records readings (with original kernel timestamps and the hub's receive time), episodes with their label and timings, worker starts, errors, failures, and exits, and a `hub stop` summary with totals; and it is `fsync()`ed at the end of any pass of the hub's loop that wrote something (a pass waits at most 100 ms for messages, less when messages arrive).

### What We Record

Every time one of our sensors changes state, the program records an event in the log file. Each event includes:

- The date and time the event was recorded
- A monotonic timestamp (from the kernel for edge events)
- Which sensor triggered the event (`beam_lo`, `beam_hi`, or `door`)
- The GPIO number, the edge type (rising or falling), and the new state (blocked, clear, open, or closed)

The program also records the starting state of each sensor and adds a message whenever monitoring starts or stops. This helps us separate different monitoring sessions and spot when something might have gone wrong.

### How Data Is Saved

Instead of saving sensor readings at a set interval, our program only records events when something changes. This means the amount of data saved depends on how much activity happens around the doorway.

We use the `write()` system call to add events to the log file and `fsync()` to make sure the data reaches storage. Rather than calling `fsync()` after every single event, we call it once after each batch of events to avoid unnecessary writes to the microSD card. If opening, writing, or syncing the log fails, the program exits with an error instead of running without saving events.

The log is opened in append mode, so new events are added to the end of the file instead of overwriting earlier recordings. We tested this by running our program multiple times and confirming that the earlier events were still there.

### Storage Limits and Privacy

Since our project is meant to protect privacy, we don't collect any images or audio. We only record sensor states and timestamps. However, those timestamps can still reveal activity patterns, such as when someone is home, when they leave, or when they go to sleep, so we still treat the log as sensitive.

Because of this, the log file is created with permissions that only let its owner (the user running the program) read and write it. `events.log` (`sensortest`) still grows until we remove it by hand.

**Hub log retention (J3, 2026-12-06).** Policy: **split, never delete.**

- Before a line would take `hub.log` past the limit (`-S` KiB, default 16384 = 16 MiB), the hub `fsync()`s it and gives it the first free name `hub.log.N` (N = 1, 2, ...), using `link()`, which fails instead of replacing an existing file. It then removes the old name, `fsync()`s the directory, and opens a new `hub.log` (mode 0600, created with `O_EXCL`). Its first line is `log-continued from hub.log.N`. Higher N means newer; the live `hub.log` is always the newest.
- No line is cut, repeated, or reordered across files (each line is written whole to one file, and a line that triggered rotation is timestamped after the `log-continued` line). Rotated files keep their 0600 mode.
- **The hub never deletes a log.** Deleting old files is a manual step, so a soak log, or anything else we must submit, cannot be removed automatically. Our earlier goal of keeping only the last seven days is dropped for now, because an automatic rule could delete required evidence.
- If renaming fails (for example, a file system without hard links), the hub turns rotation off, says so on stderr, and keeps appending to the same file, so no line is lost.
- Disk use is therefore bounded only by the SD card. Measured rates: a quiet day is small (about 20 KB in 5 hours, `evidence/hub-j2-health-2026-12-06.md`), but a flooding beam wrote 171 KB in 36 s (`evidence/hub-j2-live-flood-2026-12-06.log`), about 400 MB a day, mostly `reading` lines. Reading lines are evidence and are never limited; repeated identical **error** lines are (one full line, then one `repeated N more times` line per second per sensor).
- **Warning instead of deleting:** every `health hub` line includes `disk_free=` (MB = 10^6 bytes, space available to the hub on the log's file system), and while it is below `-F` MB (default 200; 0 turns it off) each report adds a `low-disk` line saying to move or delete old `hub.log.N` files by hand.
- Tested: `test_log_rotation()` (SIMULATED workers, 2 KiB limit) and a live run with the real workers (`evidence/hub-j3-live-2026-12-06/`).

### Power Loss and Incomplete Writes

One problem we need to consider is what happens if the Raspberry Pi suddenly loses power while saving an event. Even though we use `fsync()` to reduce the chance of losing data, an unexpected shutdown could still lose recent events or leave an incomplete line in the log.

Because each session has a start and stop message, a session with no stop message could mean the program crashed or the Pi lost power. For now, we would manually inspect the log after a failure. Later, we plan to add a basic recovery check that finds incomplete entries and keeps them from being used when processing sensor activity.

## 5. Constraints and Substitutions

While working on this project, we've had to make a few decisions based on cost, the hardware we have available, and what we can actually build during the semester. Our current setup works, but there are still some limitations.

### Sensor Limitations

Ideally we would have a more accurate way to measure the height of something passing through the doorway. Instead, we are using two inexpensive infrared break-beam sensors mounted at different heights.

This gives us an estimate of whether something is human-sized or pet-sized without needing a camera. However, the sensors cannot measure someone's true height. A person crouching, a pet jumping, or someone carrying an object could cause incorrect readings. We plan to handle situations where the sensors don't give enough information to make a confident classification.

### Wiring and Mounting

All three sensors are installed at the doorway and were tested there on 2026-12-06 (C1: `evidence/c1-doorway-20261206.md`). The lower beam is 18 inches above the floor and the upper beam is 5 feet, 4 inches.

One problem we ran into before mounting was that the wires included with the sensors weren't long enough to reach across the door frame.

Another issue was that our break-beam receivers output around 5 V, while the Raspberry Pi's GPIO pins can only safely handle 3.3 V. We used two 100 kΩ resistors as a voltage divider for each receiver to lower the signal voltage, and we tested the circuits with a multimeter before connecting them to the GPIO pins.

### Raspberry Pi and Storage

We decided to use a Raspberry Pi 5 with 2 GB of RAM. It has enough processing power for our project and lets us use Linux features like GPIO edge detection and process management.

One limitation is that we're saving our data to a microSD card, and repeated writes can eventually wear the card down. Power loss is also a risk (see Section 4), and we still need to test how the system behaves after an unexpected shutdown.

### Testing Limitations

We also don't have a large collection of real doorway activity to test our system with yet. So far, we've mainly tested the sensors ourselves by blocking the beams and moving the door magnet.

As we continue, we plan to collect labeled test events using people and pet-sized objects. This should help us figure out how accurately the system can tell the types of activity apart. We'll keep simulated pet-sized tests separate from real-world observations and label them clearly, so our results aren't misleading.

## 6. Evaluation Plan

To figure out how well our room monitor works, we plan to run tests measuring accuracy, performance, and reliability. We want to make sure the sensors detect activity correctly and that the Raspberry Pi can handle everything without using too many resources.

### Sensor Accuracy

The first version of the classifier is implemented and runs inside the hub. We tested how accurately it distinguishes human-sized and pet-sized activity with 30 scored trials at the mounted doorway (C2, 2026-12-06): 27 were correct (90%). See `EVALUATION.md`. The original plan was:

Record at least 30 test events using people and smaller objects passing through the doorway. For each test, we will record what actually passed through the doorway and compare it with what our program detected. Our goal is at least 90% accuracy for normal test cases. We will also record situations where the system cannot confidently determine what caused the interruption.

### Event Detection and CPU Usage

We also want to compare our interrupt-driven GPIO system with a basic polling version that repeatedly checks the sensors. We will measure how long it takes the program to respond to sensor events and how much CPU each approach uses, running repeated tests both while the Raspberry Pi is idle and while it is handling extra CPU load.

We will record the average, median, 95th percentile, and maximum detection times instead of relying on just one measurement. Our initial goal is to keep the 95th percentile detection delay below 100 ms, even under extra CPU load. We will also measure CPU and memory usage with Linux tools to see whether interrupt-driven monitoring is more efficient than continuously checking the GPIO pins.

### Reliability and Fault Testing

Our final system will need to run for at least 48 hours without anyone checking on it. During this test, we plan to log hourly updates showing whether the processes are running, how much memory they are using, and how many sensor events have been recorded.

We will also intentionally cause problems, such as disconnecting a sensor or terminating a sensor process. The hub already detects a crashed worker and keeps running with the other sensors. With automatic restart (J1), the target is for the hub to detect a crashed worker and have its replacement reporting again within 10 seconds; the two live `kill -9` checks on 2026-12-06 measured 0.53 s and 0.64 s. We'll check the logs afterward to see whether the system recognized each problem and recovered correctly.

### Storage Testing

Finally, we want to test whether our event logging saves information correctly. We've already confirmed that events are written to `events.log`, that restarting the program does not overwrite earlier recordings, and that the program exits with an error when saving data fails.

Next, we plan to simulate unexpected shutdowns to see how much data could be lost or left incomplete, and check whether the log is still readable after restarting the program.

## 7. Ownership Map (Proposed)

Since this is a two-person project, we each need to be responsible for, and able to defend, specific parts of the system.

### What each of us has built so far

This is history, not a proposal. Cole wired the sensors and wrote `tools/sensortest` (sensor monitoring and Mechanism B) and the first classifier (`src/classifier/`, merged in PR #3). Cole, working with Claude Code, also started the Mechanism E code on 2026-12-03 (`src/common/msg.h`, `src/hub/`, `src/sensord/`). The commit history is the record of who wrote what.

### Revised split for the remaining work (proposed, 2026-12-03)

Cole supports this split. **Jonah has not confirmed it yet.** It is a proposal, and work can start on either side before it is settled. Section 9 explains each task.

**Cole:**

- Mounting and aligning the sensors in the doorway (C1)
- Labeled doorway trials, classifier threshold tuning, and accuracy evaluation (C2)
- The interrupt-vs-polling CPU and timing comparison for Mechanism B (C3)
- Quantitative testing of the door's debounce (C4)

**Jonah:**

- Automatic worker restart in the hub (J1)
- Periodic health reports: process liveness, memory and CPU measurements, and event totals (J2)
- Useful startup error messages, and log retention that keeps required evidence (J3)
- The top-level `Makefile` and `README.md` (J4)

**Both:**

- Reviewing each other's code
- Real fault tests on the Pi, the final 48-hour run, `EVALUATION.md`, and the demo (Section 9, "Shared finish")

**Each of us, for our own work:** raw Claude Code transcripts, `PROMPTLOG.md`, `REFLECTION.md`, and preparing to explain and modify our own code line by line.

**Earlier versions of this section:** M2 proposed Jonah as the classification lead. On 2026-12-01 Cole started the classifier, and the proposal changed to Cole on sensors, Mechanism B, and classification, and Jonah on Mechanism E. The split above replaces that proposal. Since much of Mechanism E now exists, Jonah's part is finishing it (restart, health reports, startup errors, retention) and the build, rather than building it from scratch.

## 8. AI-Use Plan

We're using Claude Code to help us develop and troubleshoot our project, but we still need to understand and test the code ourselves. Our plan is to use it for smaller programming tasks, reviewing code, explaining unfamiliar C and Linux concepts, and helping us figure out problems when something doesn't work.

Rather than asking Claude to build the entire project at once, we've been working on individual features and testing them before moving on. For example, we first tested the sensors separately, then got all three working in one C program, and later added event logging. We also physically tested the wiring and measured the sensor voltages instead of assuming the code or wiring was correct.

We won't use Claude Code or any other AI model inside the actual room monitor. The finished program will be C code that runs locally on the Raspberry Pi, including our own rules for processing sensor events and making classifications. It won't need an AI service or an internet connection to work.

We'll keep our project instructions in `CLAUDE.md`, save our raw Claude Code transcripts, review changes before committing them, and test the code on the Raspberry Pi. We also plan to review each other's work and use a separate Claude session to check for problems we may have missed. Our goal is to use AI as a tool to help with development, not as a replacement for understanding how the project works.

## 9. Remaining-Work Roadmap

This section lists everything left to build, measure, and submit, as of 2026-12-03. Each task says what it is in plain language, where the relevant code is, and how we will know it is done. Task IDs (J1, C2, ...) follow the proposed split in Section 7. That split is not confirmed yet, so treat the IDs as labels, not assignments.

### Terms used here

- **Worker:** one `sensord` process. It watches one sensor and sends messages to the hub.
- **Hub:** the `hub` process. It starts the workers, orders their readings, runs the classifier, writes the log, and watches for failed workers.
- **Generation (`gen`):** a number the hub gives each worker it starts for a sensor: 1 for the first, 2 for the first replacement, and so on. Every message carries it, so a message from an old worker is never mistaken for one from its replacement.
- **Reap:** collect a finished child's exit status with `waitpid()`. Until a child is reaped it stays a "zombie" process entry.
- **Socketpair:** a pair of connected local sockets with no network address. Each worker gets a fresh one.
- **Backoff:** waiting longer between restarts each time a worker keeps failing, so a broken sensor cannot make the hub restart it in a tight loop.
- **Unavailable / unknown:** after a worker fails, the hub tells the classifier that sensor's state is unknown from the failure time. Episodes that overlap that gap are marked **degraded** and labeled `uncertain`.
- **Watermark / `safe_ns`:** each worker's promise of how far in time it has sent everything; the hub only classifies readings older than every worker's promise (Section 2, "Hub ordering rules").
- **SYNTHETIC / SIMULATED:** SYNTHETIC tests feed hand-written sequences to pure-C logic. SIMULATED tests run the real processes with fake sensor input. Neither is live data.
- **RSS:** resident set size, the physical memory a process is using.
- **Soak:** the required 48-hour unattended run.

### What the existing evidence does and does not show

| Evidence | Shows | Does not show |
|---|---|---|
| SYNTHETIC unit tests (classifier, ordering) | The logic follows the written rules, including restart handling in `order.c` | That the rules are accurate in a doorway |
| SIMULATED process tests (worker, hub) | Real processes, sockets, signals, reaping, and logging behave as designed | Behavior with real GPIO timing |
| Hardware smoke test (`make hwtest`) | A real worker gets its line, reports a startup state and progress, and stops cleanly | Classification or failure handling |
| Hand-operated bench checks (`evidence/mechb-bench-tests-2026-11-15.md`, `evidence/hub-bench-2026-12-03.md`, `evidence/hub-j1-restart-2026-12-06.md`, `evidence/hub-j1-live-session-2026-12-06.md`) | The whole chain works with real sensors: three workers, ordering, classifier, log, clean stop | Accuracy (one unscripted action per check, beams not mounted, thresholds uncalibrated), latency, or reliability over time |

### J1. Automatic worker restart (Jonah's proposed first milestone)

**Status: done 2026-12-06** (Jonah; branch `j1-worker-restart`, commit 4d88335). Against the checks under "Done when" below:

- SIMULATED kill test: done, by updating `test_worker_exit_others_continue()` (kept, not deleted; reason in the commit message). It checks the failure, `signal=9`, the 500 ms backoff, gen 2 with a new pid and an `initial` reading, a `DEGRADED` uncertain episode in the gap, a clean `human-sized` episode after recovery, and that beam_lo and door keep their gen 1 workers.
- Repeated failures and a program that cannot start: `test_start_failure()` checks restarts at 0.5, 1, and 2 s with no tight loop.
- Stalled worker: new `test_stalled_worker()` (SIGSTOP; killed after the 3 s stall timeout, reaped, replaced).
- SIGTERM during a backoff wait: checked in `test_start_failure()` (no `worker-started` after `hub stopping`, pending restart logged as cancelled, `hub stop`, exit 0). Ctrl+C during a live run also started no restart (`evidence/hub-j1-live-session-2026-12-06.md`).
- `make test` and `make asan` pass in `src/hub` on the Pi.
- Live `kill -9` on the Pi: first reading from the replacement 0.53 s and 0.64 s after the kill (target 10 s): `evidence/hub-j1-restart-2026-12-06.md`, `evidence/hub-j1-live-session-2026-12-06.md`.

Stress checks on the Pi (`evidence/hub-j1-stress-2026-12-06.md`): a busy GPIO line gave delays of 0.5 to 16 s and recovered once released; 150 s of killing every worker reached and held the 30 s cap, with the hub's fds, children, zombies, and RSS unchanged after 30 restarts; the delay reset to 0.5 s after a worker ran 60 s; and a failed worker that kept running was SIGKILLed 3.006 s after failing. Still not covered: retry after a `socketpair` or `fork` failure (in the code, hard to cause), and a degraded episode in the gap with real beams (SIMULATED only). The plan below is kept as the record of what was asked for.

**Goal:** when one worker fails, the hub replaces it while the other two keep running and classifying. Before J1, the failed sensor stayed unavailable until the whole hub was restarted.

**First milestone check:** on the Pi, `kill -9` one live worker. The log shows the failure, the sensor becoming unavailable, a new worker for that sensor with the next `gen` and a new pid, and its first reading. The other two workers keep their pids and their readings keep appearing throughout.

**Where the code is:**

- `src/hub/hub.c`: `struct slot` (per-sensor pid, socket, gen, failed and kill flags); `on_order()` (the `ORD_OUT_WORKER_FAILED` case sets `failed` and `kill`); `act_on_failures()` (sends SIGKILL if asked, closes the old socket); `reap()` (collects exited children); `step()` (one loop pass); `start_worker()`; and the shutdown loop at the end of `main()`.
- `src/hub/order.c`: `ord_worker_started()` already accepts a replacement: it requires the sensor to be down, the new `gen` to be higher, and the fork time to be at or after the classifier's time. `test_failure_and_restart()` in `src/hub/test_order.c` tests this with SYNTHETIC input. `order.c` should not need changes.
- `src/hub/test_hub.c`: SIMULATED process tests.

**How to extend the hub:**

1. **Collect the old child before replacing it.** Only start a replacement once the old worker has been reaped (`slots[s].pid == 0`) and its socket is closed (`sock == -1`). The old process holds the sensor's GPIO line until it exits, so a new worker started earlier would fail to get the line. Some failures (exited, `BYE`, fatal `ERROR`) arrive with `kill=no` because the worker is expected to exit by itself. If it has not been reaped within a deadline (for example the same 3 s the shutdown uses), send SIGKILL.
2. **Schedule retries without blocking the other sensors.** Never `sleep()` in the hub: the other workers' messages must keep being read. Instead, add to `struct slot` the time the next restart is due and the current backoff. Each pass of `step()` already wakes at least every 100 ms (`LOOP_MS`), so checking "failed, reaped, and due" there is enough. Backoff per the design: 0.5 s, doubling to at most 30 s, reset after the worker has run 60 s without failing (record when each gen started). Also retry when `start_worker()` itself fails (`socketpair` or `fork` error): today that leaves the slot with no worker and no `failed` flag, so it would never be retried.
3. **Use a fresh connection and generation number.** Call `start_worker()`. It already increments `gen`, creates a new close-on-exec socketpair, reads the fork time, and calls `ord_worker_started()`. Check that call's return value, which is ignored today. Messages still in flight from the old worker will be logged as `discarded ... reason=stale` and change nothing.
4. **Preserve unavailable periods and original timestamps.** The hub must not feed any made-up state during recovery. `order.c` already records the sensor as unknown from the failure time and brings it back only with the new worker's `INITIAL` reading. Log a restart line with the sensor, the old and new gen, the new pid, and the backoff used, so the unavailable period is readable from the log: from the `unavailable ... t=` line to the new gen's `initial ... t=` reading. Readings keep their original kernel timestamps, as today.
5. **No restarts during shutdown.** Once `stop_requested` is set, schedule no new restarts and cancel pending ones. During shutdown every worker reports `BYE`, which the ordering module reports as a stop. Those must not trigger restarts. Check both ways of stopping: Ctrl+C in a terminal (the workers get SIGINT too, because they share the terminal's process group; see the note in `evidence/hub-bench-2026-12-03.md`) and SIGTERM sent to the hub alone.
6. Update the text that says restart is missing: the `(restart not implemented yet)` log text in `on_order()`, the `hub start` line, the comment at the top of `hub.c`, and the docs.

**Done when:**

- A new SIMULATED test in `test_hub.c`: kill beam_hi's worker. The log shows `worker-failed beam_hi gen=1`, `worker-exit ... signal=9`, then `worker-started beam_hi gen=2` with a different pid, then a gen 2 `initial` reading. beam_lo and door keep their pids and have no failures. An episode during the gap is `uncertain` and `DEGRADED`; a both-beam episode after recovery is `human-sized` and not degraded.
- `test_worker_exit_others_continue()` currently checks that the sensor stays unavailable. Once restart exists, that expectation is intentionally wrong. Update it in the same commit as the restart code, keep every other check, and say why in the commit message. Do not delete it.
- Repeated failures: a worker that always exits right away is restarted with growing gaps, capped at 30 s, and the hub does not spin.
- A worker program that cannot start is retried with backoff.
- A stalled worker (sends its startup messages, then nothing) is killed after the stall timeout, reaped, and replaced.
- SIGTERM during a backoff wait starts no new worker; the hub writes `hub stop`, exits 0, and leaves no child running.
- `make test` and `make asan` pass in `src/hub`.
- Live on the Pi: `kill -9` one real worker; the replacement's first reading arrives within 10 s (the Section 6 target). Save the log under `evidence/` with a short note, as was done for the bench checks.

### J2. Periodic health reports

**Status: done 2026-12-06** (Jonah; branch `j2-health-reports`, commit bc2fed7). Against the checks under "Done when" below:

- SIMULATED test with a short interval: `test_health_reports()` runs the hub with `-R 1`, checks the totals after a `human-sized` episode (`episodes=1 human=1 ...`, beam readings and edges), then kills beam_hi and checks the next report shows gen 2, the new pid, `restart_count=1`, and `restarts_total=1`; the last report comes right before `hub stopping` and none after. `test_bad_report_interval()` checks that `-R 0`, `3601`, `abc`, `5x`, and an empty value exit with status 2.
- A worker exiting while its `/proc` files are read: `proc_usage()` logs `?` when a file cannot be opened or parsed. That path is in the code; no test races an exit against the read on purpose.
- `make test` and `make asan` pass in `src/hub` on the Pi.
- Live run of a few hours: 4 h 53 min with the default 15-minute interval on the portable Pi (`evidence/hub-j2-health-2026-12-06.md`). 21 reports, 900 s apart; the RSS of the hub (1600 kB) and of each worker was the same in every report; no restarts or faults; orderly stop. A short `-R 10` run caught a beam_lo edge flood (loose beam) where the queue overflow dropped the healthy door and beam_hi workers; that is an open question for the soak, listed in the evidence note.

The plan below is kept as the record of what was asked for.

**Goal:** the soak requires a log line at least every hour showing that the system is alive, how much memory it uses, and cumulative event counts. Today totals appear only in the final `hub stop` line.

**Where the code is:** `step()` in `hub.c` (add a "health report due" check like the restart check in J1); `main()` (an option for the interval, so tests can use seconds instead of an hour); the counters in `struct ord_counts` (`o.n`: episodes, applied readings, timing faults, invalidations, discards, failures, overflows); and `drain()`, where each worker's `PROGRESS` message arrives with its own counters (`edges`, `readings`, `lost`, `resyncs` in `struct dm_msg`). The hub ignores those counters today.

**What a report should contain:**

- Hub uptime, and for each sensor: running or unavailable, pid, gen, restart count, and time since its last progress message.
- Memory: RSS of the hub and of each worker. One local way is the `VmRSS` line in `/proc/<pid>/status`.
- CPU time used so far by the hub and each worker. One local way is the `utime` and `stime` fields of `/proc/<pid>/stat`.
- Event totals: the `o.n` counters, episodes per label (a new count), and the latest worker counters (edges, lost edges, resyncs).
- A first report shortly after startup, so a short run also shows one.

**Done when:** a SIMULATED test with a short interval sees at least two reports whose counts match the injected events; after a restart (J1) the report shows the new pid and gen and a higher restart count; a worker exiting while its `/proc` files are being read is handled without crashing; `make asan` passes; and a live run of a few hours shows hourly reports with RSS that does not keep growing.

### J3. Useful startup errors and log retention

**Status: done 2026-12-06** (Jonah; branch `j3-errors-retention`). Against the checks under "Done when" below:

- Missing worker program: `worker-exec-failed <sensor> gen=N: cannot run worker program <path>: No such file or directory` in the log, and one stderr line with how to fix it (`test_start_failure()`; live in `evidence/hub-j3-live-2026-12-06/`).
- Busy GPIO line: `worker-error beam_hi gen=1 code=2 fatal: GPIO22 line request refused: line busy (...) or no permission`. Every error code is named (`error_text()` in `hub.c`). `test_busy_line()` (SIMULATED) and live with `gpiomon` holding GPIO22.
- Bad `-P`: refused with one stderr line and exit 2 before anything starts; the range is 1 to 1500 ms, at most half the 3 s stall timeout (`test_bad_progress_interval()`, also `-S`, and live).
- `HELLO` pid and GPIO now checked by the hub (`test_hello_mismatch()`, SIMULATED only).
- Rotation: `test_log_rotation()` with a 2 KiB limit checks every line once and in order, complete health reports across file boundaries, files within the limit, 0600, and the `log-continued` chain; the same held live with real workers (6 rotations, 72 lines, 72 unique). Policy: Section 4.
- `make test` and `make asan` pass in `src/classifier`, `src/sensord`, and `src/hub` on the Pi (hub process tests 331 checks; 3 repeat runs).

- Added after the first J3 commit: repeated non-fatal errors are collapsed (`test_repeated_errors()`: 10 lost-edge reports in 1 s give one full line and `repeated 9 more times`, and the totals match the worker's `lost=` count), and free disk space plus a `low-disk` warning are in the health report (`test_low_disk()`, and live: `evidence/hub-j3-live-2026-12-06/README.md` section 5). Hub process tests: 331 checks.

**Found while testing (for Cole; not changed here):** when `sensord` detects lost edges it sends a `RESYNC unknown` stamped at its last good edge (`last_good_ns` in `process_edges()`). After a quiet period that time is older than the progress promise the worker already sent, so the ordering module reports a timing fault and drops the worker (seen in SIMULATED tests: a repeated edge right after `INITIAL` gives `worker-failed ... reason=timing`). This is probably why beam_lo failed with `reason=timing` and logged 92 timing faults in the J2 flood. Possible fixes: stamp the RESYNC at the worker's current promise instead, or let the ordering module accept a RESYNC unknown that is older than the promise. Both change the Section 2 ordering contract, so they need a joint decision.

Not done: a test where `link()` fails, and a live flood with the collapsed error lines. The plan below is kept as the record of what was asked for.

**Startup errors.** Today some failures are hard to diagnose:

- If the worker program cannot be executed, the child exits with status 127 and the log does not say why. That is how the two failed launches in `evidence/hub-bench-2026-12-03.md` looked. Options: check the worker path with `access(path, X_OK)` before starting, and/or pass the `exec` error number back to the hub through a close-on-exec pipe.
- Worker errors are logged as numbers (`worker-error beam_lo gen=1 code=2 fatal`). Log the name from `enum dm_error` in `msg.h` as well. For example, code 2 means the line request was refused, which usually means `sensortest` or another hub is holding the line.
- The design says the hub checks each `HELLO`'s pid and GPIO against what it started. `order.c` checks the sensor, gen, and message order, but not pid or GPIO. Add that check.

**Log retention.** `hub.log` grows without limit. Choose and document a policy (for example, rotate to a numbered file at a size limit and keep a fixed number). It must never delete or cut evidence we need to submit, such as a soak log, and rotated files must stay owner-only (0600).

**Done when:** a missing worker program, a busy GPIO line, and a bad `-P` value (today the hub passes it on unchecked and every worker exits with status 2) each produce one readable log or terminal line naming the cause; a test with a small size limit shows rotation keeps the newest lines without losing or duplicating any; and the policy is written in Section 4.

### J4. Top-level build and README

**Status: done 2026-12-07** (Jonah; branch `j4-build-readme`). The top-level `Makefile` has `make`, `make test`, `make asan`, `make hwtest`, `make run` (with `HUB_ARGS`), and `make clean`, each running the component Makefiles. `make memcheck`, `make soakcheck`, and `make deploy` (optional in the spec) are not implemented. `README.md` covers the OS (Debian 13 for libgpiod v2), wiring with the beam dividers, packages (`build-essential libgpiod-dev gpiod`, checked on the Pi), the `gpio` group, build and tests, running, hub options, reading the log, troubleshooting, and the layout. The `sensord` and `sensortest` Makefiles now fall back to `-lgpiod` without `pkg-config`. Against "Done when": the README was followed step by step in a fresh export of the commit (`git archive`; the Pi has no `git`) on a Pi **without** `pkg-config`: `make`, `make test`, `make asan`, `make hwtest`, and `make run` all exited 0 (`evidence/j4-fresh-build-2026-12-07/`). Not covered: a freshly installed OS, Raspberry Pi OS, and a non-root user. Jonah checked the README's beam-divider wiring against his board: it matches. The plan below is kept as the record of what was asked for.

**Goal:** a TA can go from a clean Pi to the running system using only `README.md`.

- A top-level `Makefile` that builds and tests every component (`tools/sensortest`, `src/classifier`, `src/hub`, `src/sensord`) with `make`, `make test`, and `make asan`. The spec also suggests `make memcheck`, `make soakcheck`, and `make deploy PI=pi@<host>`; those are optional.
- `README.md`: packages to install (libgpiod v2 headers and the `gpiod` tools; confirm the exact package names on the Pi), the wiring table including the voltage dividers on the beam receivers, how to build, how to run the hub, where the log goes, and how to run the tests.
- The hub's default worker path is `../sensord/sensord`, relative to the current directory. The README and Makefile must either run it from `src/hub` or pass `-w` explicitly.

**Done when:** on a fresh clone, following the README word for word builds and starts the hub, and a top-level `make test` passes with `-Wall -Wextra -Werror`.

### Cole's tasks (C1 to C4)

- **C1. Mount and align the beams: done 2026-12-06.** The log and heights are in `evidence/c1-doorway-20261206.md`. The task was: mount the beams in the doorway, `beam_lo` below `beam_hi`, and record the heights. Done when both beams read clear at rest and blocked when crossed, in a `sensortest` log saved under `evidence/`. Note: earlier bench logs (sensortest runs, and a hub smoke run at 11:32 on 2026-12-03) started with both beams blocked, while the later 2026-12-03 hub runs started with both clear. This was not investigated.
- **C2. Labeled doorway trials and accuracy: done 2026-12-06.** 27 of 30 correct (90%), with the existing thresholds kept after the pilot. Results are in `EVALUATION.md`, with evidence in `evidence/c2-doorway-20261206.md`. The task was: At least 30 labeled live trials (people, and pet-sized objects, labeled as stand-ins where no real pet is used). Tune the three thresholds in `cls_default_config()` (`src/classifier/classifier.c`; see `classifier.h`) on some trials and report accuracy on others. The hub currently always uses the defaults, so tuning may need hub options or new defaults. Done when `EVALUATION.md` has the raw logs, a table of true vs. predicted labels, and the accuracy against the 90% goal.
- **C3. Mechanism B comparison: done 2026-12-06.** Results are in `EVALUATION.md`, with the method and raw data in `evidence/c3-mechanism-b-20261206.md`. The task was: CPU use and timing of `sensortest` in edge mode vs. polling mode, idle and under load, reporting mean, median, p95, and maximum (Section 6). Measuring latency needs a reference time for the real change; decide and document the method before collecting data.
- **C4. Door debounce: live test done 2026-12-06.** Results are in `EVALUATION.md` and `evidence/c4-door-debounce-20261206.md`. **The exact delay from the physical switch change to the kernel's filtered timestamp remains unmeasured**; the two runs used separate door movements. The task was: Check the assumptions in Section 2 ("Assumptions vs. verified behavior"): when the debounced door timestamp falls relative to the physical change, and whether bounces are suppressed. Done when the method and numbers are in `EVALUATION.md`.

### Shared finish (both of us, in this order)

1. **Finish implementation and measurements.** J1 to J4 and C1 to C4 are done and merged.
2. **Review and real fault tests.** Each of us reviews the other's code. On the Pi, with live sensors, run real faults: `kill -9` on a worker, and unplugging a sensor. Unplugging has never been tried; the log will show what the worker actually reports. Each fault's log must show detection, degraded running, and recovery.
3. **Fix the build and configuration.** Record the commit hash, the exact command line, the thresholds, and the Pi OS and kernel version. No code or configuration changes during the run. If a bug forces a change, fix it, record the new build, and start the 48 hours over.
4. **Run 48 continuous hours** with live sensors, mounted in the doorway. The log must show a timestamped startup, health reports at least hourly (liveness, RSS, event totals), at least one injected fault with detection, degradation, and recovery, and an orderly end (`hub stop`). Copy the raw logs into `evidence/` unchanged, with checksums, as was done for the bench checks.
5. **Evaluation and submission.** Write `EVALUATION.md` from the measurements, trials, and soak; prepare the demo; check every item in the required-artifacts list in `CLAUDE.md`. Each of us copies out our own raw transcripts and finishes our own `PROMPTLOG.md` and `REFLECTION.md`.


### Changes since M2

- We added a separate worker process for each sensor. The hub orders their readings, runs the classifier, and restarts a worker if it fails.
- We added health reports so the soak log could show which workers were running, how much memory they used, and how much CPU time they accumulated.
- Testing the mounted doorway exposed a limitation: when the lower beam lost alignment, its readings could look like a pet-sized pass. We moved the lower beam to a more stable spot during the soak and documented the adjustment in EVALUATION.md.