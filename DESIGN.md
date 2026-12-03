# CS 370 Term Project - Design Document

## 1. System Architecture

Our project is a privacy-friendly room monitor built with a Raspberry Pi 5, two infrared break-beam sensors, and a magnetic reed switch. The purpose is to detect activity at a doorway and eventually distinguish between human-sized and pet-sized activity without using cameras or microphones.

The two break-beam sensors will be mounted vertically, one above the other. The lower sensor, `beam_lo`, is connected to GPIO17, and the upper sensor, `beam_hi`, is connected to GPIO22. The magnetic reed switch (`door`) uses GPIO27 to detect whether the door is open or closed.

### Architecture Diagram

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

Right now, one process and one thread handle all three sensors. The program prints each event to the terminal and appends it to `events.log`. Each line has a timestamp, the sensor name, the GPIO number, and the new state. The log also records the starting state of each sensor and when the program starts and stops.

**Current status:** All three sensors have been tested working together, and their events are being recorded to `events.log`. The program now also has an optional polling mode (`-p`, see Mechanism B). A first version of the activity classifier exists as a separate C module (`src/classifier/`, see below) with unit tests on synthetic data. It is not yet connected to the live sensors. Process isolation, automatic recovery, and the 48-hour soak test are planned but not done yet.

### Activity Classification (first version, rules proposed)

The classifier is pure C with no GPIO, file, clock, or IPC calls. The caller passes in each sensor state change with its monotonic timestamp, plus periodic time updates. That lets us test it on exact synthetic sequences now, and later feed it from the sensor processes. The rules below are our current proposal, not settled design. All timing values are configurable, uncalibrated guesses that we will tune with labeled trials once the beams are mounted.

- An **episode** starts when a beam becomes blocked. It ends when both beams have been clear for a quiet window (1000 ms). We only label it at the end, so a lower-beam block is never called pet-sized while an upper-beam block could still follow.
- **Human-sized:** both beams were blocked at the same time for at least 30 ms. **Pet-sized:** the lower beam was blocked for at least 30 ms and the upper beam never blocked. **Brief:** neither beam was blocked for 30 ms. We report these instead of assuming they are noise. **Uncertain:** anything else, including both beams blocked one after the other but never together.
- The beams only tell us size. They do not tell us which direction someone went.
- The **door** is context only: each episode records whether the door was open, closed, or unknown during it. An open door does not hold an episode open, so many episodes can happen while the door stays open.
- An episode with a beam still blocked after 30 s **times out** as uncertain, and that beam is ignored until it clears. If a beam is **unavailable**, or was already blocked when we first saw it, the episodes during that time are marked degraded and labeled uncertain, but they are still recorded.

## 2. Operating System Mechanisms

Our project will use two operating system mechanisms: interrupt-driven sensor input (Mechanism B) and a multi-process architecture with fault recovery (Mechanism E). These mechanisms will help the room monitor respond to sensor activity and keep running reliably if part of the system fails.

### Mechanism B: Interrupt-Driven Input

Our first mechanism uses Linux GPIO edge detection to monitor the sensors without having to constantly check their states.

The C program uses libgpiod to configure the GPIO pins and receive rising and falling edge events. It uses `poll()` to wait for the kernel to report events, instead of repeatedly reading each sensor in a loop. The kernel also provides timestamps that let us compare when the two break-beam sensors were interrupted.

This mechanism is useful because our sensors only need attention when their states change. Checking them continuously would use more CPU than needed, and checking too slowly could miss short interruptions.

**Status:** Edge-event monitoring is implemented and tested for all three sensors. A polling version is now implemented as an option in the same program (`sensortest -p [-i ms]`, default interval 10 ms). It requests no edge detection, reads the sensor levels at each interval, and logs only changes. Polling timestamps show when a change was observed, not when it happened, and changes shorter than the interval can be missed. Because kernel debounce only applies to edges, polling mode uses a 50 ms software debounce for the door, so door timestamps also include that confirmation wait. Both modes passed basic live manual bench tests with all three sensors (`evidence/mechb-bench-tests-2026-11-15.md`). Those tests were not accuracy or latency measurements. We still need to compare the two approaches by measuring CPU usage and event latency, and to test the debounce behavior quantitatively.

### Mechanism E: Multi-Process Architecture (selected for implementation, not implemented)

**Status:** We have chosen this design and are implementing it in steps. So far three pieces exist: the message definitions (`src/common/msg.h`); the hub's pure-C ordering module (`src/hub/order.c`, which feeds the existing classifier and is tested only with SYNTHETIC sequences); and the sensor worker `sensord` (`src/sensord/`). The worker has automated SIMULATED tests (the real worker process and socket with fake GPIO input) and an automated hardware smoke test on the Pi (line settings, startup, progress, clean stop). It has not yet been tested with deliberate sensor activity on mounted sensors. A first runnable hub (`src/hub/hub.c`) now starts one worker per sensor, each on its own close-on-exec socketpair. It passes messages, socket EOF, and exit statuses to the ordering module. It stops workers the module declares failed, reaps every child, and is the only log writer. The log records readings with their original timestamps, episodes, timing faults, invalidations, discards, errors, and worker exits. It is tested with SIMULATED workers and passed hand-operated bench checks on the Pi with the real workers and sensors (`evidence/hub-bench-2026-12-03.md`; not mounted accuracy trials). **Not implemented yet:** automatic restart of a failed worker (its sensor stays unavailable until the hub is restarted), the hourly heartbeat with RSS and event counts, and log rotation. Right now `sensortest.c` still handles all three sensors in one process, and it will stay as our diagnostic and Mechanism B comparison tool. Ownership: we proposed that Jonah own Mechanism E, but that is still pending his agreement (see Section 7).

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
- **`hub`** starts the three workers and is the only process that writes logs. It runs a single `poll()` loop with no threads and no shared memory. It puts readings in order, feeds them to the existing classifier (`cls_feed` / `cls_tick`), and restarts any worker that fails.
- `sensortest` and the hub cannot run at the same time, because they request the same GPIO lines.

#### Channel and file descriptors

- Each worker gets its own `socketpair(AF_UNIX, SOCK_SEQPACKET)`. The channel has no address and no network stack, so it is local only. SEQPACKET keeps message boundaries and delivers each worker's messages in the order they were sent. The communication is one-way: workers send and the hub only receives.
- Every descriptor the hub opens, including all sockets and the log, is created close-on-exec (`SOCK_CLOEXEC`, `O_CLOEXEC`). In the child, the worker's own end is `dup2`'d to fd 3, which clears close-on-exec for that one descriptor, and then the child calls `exec`. So a worker keeps only its own socket. It never holds the hub's end, another worker's socket, or the log. This matters because if a worker inherited another worker's socket, that socket would stay open after its real owner died, and the hub would never see the end-of-file that signals the death. The hub closes its copy of the child's end right after `fork`.
- Each restart creates a new socketpair, so a dead worker's leftover messages can never arrive on its replacement's channel.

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
    1. The worker broke its promise, so its stream is no longer trusted. It is handled as a **dropped** failure (below): the late reading and the worker's other unfed readings are discarded and logged with their original timestamps, and the sensor becomes `unknown` at `T_c`. The open episode, if any, becomes degraded and is labeled uncertain. The late reading's state is never applied, even at `T_c`, because a newer reading from that sensor may already have been fed. The hub restarts the worker, and the sensor's next known state comes only from the new worker's fresh `INITIAL` reading.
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
- **Restart:** the hub reaps the old process first, so its GPIO line is free. It waits a backoff (0.5 s, doubling up to 30 s, reset after 60 s of stable running), reads the clock (`T_fork`), and starts `gen + 1`. The sensor rejoins `W` immediately with `F[s] = T_fork`. Every frontier is a clock reading the hub has already received, so `T_c ≤ W ≤ T_fork`. The new worker's `INITIAL` is stamped after `T_fork`, so it can always be fed in order. If no `HELLO` and `INITIAL` arrive within the startup timeout (3 s), that counts as another failure.

#### Example sequences (times in ms, `Q` = 10)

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
- The hub supervises the workers, but nothing supervises the hub. If the hub dies, each worker exits within about 5 s. A system service manager could restart the hub. That is a possible addition, not part of this design.
- The ordering logic (frontiers, the pending queue, `W`, timing faults) is pure C with no I/O, like the classifier (`src/hub/order.c`). That way it can be unit-tested with labeled SYNTHETIC sequences, including the five examples above (`src/hub/test_order.c`).

## 3. Failure Modes and Recovery

There are several things that could go wrong with our room monitor. For each one, we want to know how we would recognize it, what the system should do, and what information would be available afterward.

| Failure | How We Detect It | Response | Log Evidence |
|---|---|---|---|
| Break-beam disconnected or misaligned | Unexpected readings, followed by a physical check | Check wiring and alignment; later, flag unreliable readings | Recent sensor events; warnings planned |
| Reed switch stops working | Door reading does not change during testing | Keep monitoring the beams and check the switch | Last door state; warnings planned |
| Missed GPIO events | Planned: check event sequence numbers for gaps | Planned: count missed events and avoid unreliable classifications | Event-loss warnings planned |
| Monitoring program crashes | Program exits unexpectedly; supervisor planned | Restart manually for now; automatic restart later | Missing `stop` message |
| Storage becomes full or fails | `write()` or `fsync()` reports an error | Print an error and exit | Terminal error; log may be incomplete |
| Raspberry Pi loses power | Monitoring stops unexpectedly | Restart after power returns and inspect the log | Missing `stop` message or incomplete line |
| Sensor worker crashes or hangs (selected design, not implemented) | Hub sees socket end-of-file, `waitpid`, or no progress for the stall timeout | Mark that sensor unknown, keep classifying with the others, restart with backoff (Section 2, Mechanism E) | Worker failure and restart lines with pid, gen, and exit status planned |

### Current and Planned Recovery

Right now, our program handles basic GPIO and file-writing errors and records when monitoring starts and stops. We've tested what happens when saving data fails, and the program correctly exits with an error.

We still need to implement the supervisor, automatic sensor warnings, and checks for missed events. We'll test these features later to see whether the system actually handles the failures the way we've planned.

## 4. Storage and Data Design

Our room monitor needs to save sensor activity so we can look back at it later, even after the program stops running. To do this, our C program saves sensor events to a file named `events.log` on the Raspberry Pi's microSD card.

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

Because of this, the log file is created with permissions that only let its owner (the user running the program) read and write it. Currently, the file keeps growing until we manually remove it. For the finished project, we plan to automatically delete older records, with a goal of keeping only the most recent seven days of activity.

### Power Loss and Incomplete Writes

One problem we need to consider is what happens if the Raspberry Pi suddenly loses power while saving an event. Even though we use `fsync()` to reduce the chance of losing data, an unexpected shutdown could still lose recent events or leave an incomplete line in the log.

Because each session has a start and stop message, a session with no stop message could mean the program crashed or the Pi lost power. For now, we would manually inspect the log after a failure. Later, we plan to add a basic recovery check that finds incomplete entries and keeps them from being used when processing sensor activity.

## 5. Constraints and Substitutions

While working on this project, we've had to make a few decisions based on cost, the hardware we have available, and what we can actually build during the semester. Our current setup works, but there are still some limitations.

### Sensor Limitations

Ideally we would have a more accurate way to measure the height of something passing through the doorway. Instead, we are using two inexpensive infrared break-beam sensors mounted at different heights.

This gives us an estimate of whether something is human-sized or pet-sized without needing a camera. However, the sensors cannot measure someone's true height. A person crouching, a pet jumping, or someone carrying an object could cause incorrect readings. We plan to handle situations where the sensors don't give enough information to make a confident classification.

### Wiring and Mounting

Right now all three sensors are connected on a breadboard and have been tested successfully. However, we haven't permanently mounted them around the doorway yet.

One problem we ran into is that the wires included with the sensors aren't long enough to reach across the door frame. We plan to extend the wiring and secure everything in place, then test the sensors again after mounting them to make sure they still work properly.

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

Once the sensors are mounted and classification is implemented, we plan to test how accurately the system distinguishes human-sized and pet-sized activity. We will do this by recording at least 30 test events using people and smaller objects passing through the doorway.

For each test, we will record what actually passed through the doorway and compare it with what our program detected. Our goal is at least 90% accuracy for normal test cases. We will also record situations where the system cannot confidently determine what caused the interruption.

### Event Detection and CPU Usage

We also want to compare our interrupt-driven GPIO system with a basic polling version that repeatedly checks the sensors. We will measure how long it takes the program to respond to sensor events and how much CPU each approach uses, running repeated tests both while the Raspberry Pi is idle and while it is handling extra CPU load.

We will record the average, median, 95th percentile, and maximum detection times instead of relying on just one measurement. Our initial goal is to keep the 95th percentile detection delay below 100 ms, even under extra CPU load. We will also measure CPU and memory usage with Linux tools to see whether interrupt-driven monitoring is more efficient than continuously checking the GPIO pins.

### Reliability and Fault Testing

Our final system will need to run for at least 48 hours without anyone checking on it. During this test, we plan to log hourly updates showing whether the processes are running, how much memory they are using, and how many sensor events have been recorded.

We will also intentionally cause problems, such as disconnecting a sensor or terminating a sensor process. Once we implement our supervisor, we want it to detect a crashed process and restart it within 10 seconds. We'll check the logs afterward to see whether the system recognized each problem and recovered correctly.

### Storage Testing

Finally, we want to test whether our event logging saves information correctly. We've already confirmed that events are written to `events.log`, that restarting the program does not overwrite earlier recordings, and that the program exits with an error when saving data fails.

Next, we plan to simulate unexpected shutdowns to see how much data could be lost or left incomplete, and check whether the log is still readable after restarting the program.

## 7. Ownership Map (Proposed)

Since this is a two-person project, we need to divide the work so that we're each responsible for different parts of the system. This is our initial plan based on what's already been completed and what still needs to be built. We may change some responsibilities after working through the remaining tasks together.

### Cole - Hardware, Sensor Monitoring, and Mechanism B

I've been working on the Raspberry Pi setup, wiring the sensors, and writing the C code that monitors the GPIO pins and saves events to a log file. I'll continue to be responsible for these parts of the project, along with Mechanism B, which compares interrupt-driven sensor monitoring against traditional polling.

### Jonah - Process Management, Mechanism E, and Classification (Proposed)

Our proposed plan is for Jonah to take responsibility for the multi-process side of the project. This would involve separating sensor monitoring into different processes, getting those processes to communicate, and creating a supervisor that can restart them if something crashes.

These are proposed responsibilities, not features that have already been completed.

**Update (2026-12-01):** This section first proposed Jonah as the lead on classification. Cole has since started implementing the classifier (`src/classifier/`). The revised overall split, with Cole on sensors, Mechanism B, and classification, and Jonah on Mechanism E, is still a proposal until Jonah agrees to it.

### Shared Responsibilities

We'll both be involved in testing the finished system, reviewing each other's code, updating documentation, and preparing for the final demonstration. We also want to make sure we both understand how the entire project works, even if we're responsible for different parts of the code.

## 8. AI-Use Plan

We're using Claude Code to help us develop and troubleshoot our project, but we still need to understand and test the code ourselves. Our plan is to use it for smaller programming tasks, reviewing code, explaining unfamiliar C and Linux concepts, and helping us figure out problems when something doesn't work.

Rather than asking Claude to build the entire project at once, we've been working on individual features and testing them before moving on. For example, we first tested the sensors separately, then got all three working in one C program, and later added event logging. We also physically tested the wiring and measured the sensor voltages instead of assuming the code or wiring was correct.

We won't use Claude Code or any other AI model inside the actual room monitor. The finished program will be C code that runs locally on the Raspberry Pi, including our own rules for processing sensor events and making classifications. It won't need an AI service or an internet connection to work.

We'll keep our project instructions in `CLAUDE.md`, save our raw Claude Code transcripts, review changes before committing them, and test the code on the Raspberry Pi. We also plan to review each other's work and use a separate Claude session to check for problems we may have missed. Our goal is to use AI as a tool to help with development, not as a replacement for understanding how the project works.
