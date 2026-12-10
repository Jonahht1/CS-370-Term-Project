# PROMPTLOG: Jonah Tomarchio

Annotated episodes from my Claude Code sessions. Each one records what I
asked, what the agent did, what I checked against real output, and what
changed. The raw `.jsonl` transcripts are the full record; quotes here are
short. The spec asks for 6 to 10 episodes, including one revised plan, one
rejected diff, one tool-output debugging loop with real hardware evidence,
and one review of Cole's work. This file covers J1 (worker restart), J2 (health reports), J3 (readable errors and log retention), and J4 (build and README).

Lines marked **My judgment** are mine to write: they are what I defend at
the demo, so the agent does not fill them in.

---

## Episode 1: Building J1 (automatic worker restart) from the roadmap

**Date:** 2026-12-06. **Commits:** 4d88335 (code and tests), b7f6bda (docs).

**What I asked:** after Cole's message that restart and health logging had
to be ready before the soak, I asked the agent to start J1 from
`DESIGN.md` section 9.

**What the agent did:** read `hub.c`, `test_hub.c`, `order.h`, and the
relevant parts of `order.c`, then planned and wrote `supervise()`: reap the
old worker first (it holds the GPIO line), SIGKILL it if it is still running
3 s after failing, schedule a restart with backoff (0.5 s doubling to 30 s,
reset after 60 s of running), start the next `gen`, and never restart once a
stop is requested. It also made a `socketpair`/`fork` failure retryable and
stopped ignoring the return value of `ord_worker_started()`.

**Tests changed, and why:**
- `test_worker_exit_others_continue()` checked that a killed sensor *stays*
  unavailable. With restart that is intentionally wrong, so it was updated in
  the same commit (as the roadmap required), not deleted: it now checks the
  replacement, a degraded episode in the gap, and a clean one after recovery.
- New: `test_stalled_worker()` (SIGSTOP the door worker; killed after the
  3 s stall timeout and replaced).
- `test_start_failure()` now also checks the 0.5/1/2 s backoff and that
  SIGTERM during the wait starts nothing.
- `test_malformed_message()` had `count("kill=yes") == 3`. With restart, a
  replacement worker sends garbage again, so the exact count raced with the
  restarts. It became: after the hub stops, `kill=yes` count equals the
  `malformed` count and is at least 3.

**What I verified:** on the Pi, `make test` and `make asan` passed in
`src/classifier`, `src/sensord`, and `src/hub` (hub process tests 111/111,
repeated 3 more times). Live `kill -9` of the beam_hi worker recovered in
0.53 s and, when I watched it myself, 0.64 s
(`evidence/hub-j1-restart-2026-12-06.md`,
`evidence/hub-j1-live-session-2026-12-06.md`).

**Gaps the agent named:** the 30 s cap is not exercised by a test, and the
`socketpair`/`fork` retry path is in the code but untested.

**My judgment:** The `test_malformed_message` change is fair: it still
checks that every garbage message gets the worker killed. I made the wait
grow because if a sensor still can't be reached after 0.5 s and then 1 s,
it's most likely a hardware problem. Backing off stops the hub from checking
it so rapidly, which saves CPU and keeps the log from filling up.

---

## Episode 2: Revised plan, testing on the Mac vs. on the Pi

**Plan at first:** write J1 and run `make test` locally.

**What the tool output showed:** `make test` on the Mac failed to compile
(`SOCK_CLOEXEC` and `MSG_DONTWAIT` undeclared). A 6-line probe showed macOS
returns `Protocol not supported` for `socketpair(AF_UNIX, SOCK_SEQPACKET)`,
so the hub cannot run on a Mac at all. The CSU lab machines were not
reachable off campus.

**Revised plan:** compile-check on the Mac only (`-fsyntax-only` with
`-Wall -Wextra -Werror` and stand-ins for the two Linux-only names), commit
locally, and run every test on the Pi. I also decided to commit locally
only, not push to GitHub, until it was verified.

**My judgment:** From now on the Mac only compiles the code, and all
testing happens on the Pi.

---

## Episode 3: Debugging loop with real hardware, finding the Pi and a broken build

**Part A: the agent was wrong about which device was the Pi.** It swept the
LAN for Raspberry Pi MAC prefixes, found none, and found one SSH server at
192.168.10.200 whose banner was `SSH-2.0-dropbear_2025.89`. It concluded
that was "probably not the Pi" because Raspberry Pi OS uses OpenSSH. I told
it the Pi was on and had been used over SSH before. It then found
`ssh root@192.168.10.200` in my shell history, and the device itself said:

```
Linux DietPi 6.18.50+rpt-rpi-2712 ... aarch64 GNU/Linux
Raspberry Pi 5 Model B Rev 1.1
```

DietPi ships Dropbear, so the banner was not evidence against it being a Pi.

**Part B: the real worker would not link.** After installing
`build-essential libgpiod-dev gpiod` (the first install 404'd until
`apt-get update`), the SIMULATED tests passed, but `make sensord` failed:

```
line_gpiod.c:93: undefined reference to `gpiod_line_request_get_fd'
... collect2: error: ld returned 1 exit status
```

Cause: the Makefile gets libgpiod's flags from
`$(shell pkg-config --libs libgpiod 2>/dev/null)`, `pkg-config` was not
installed (`--no-install-recommends`), so the link flags were silently
empty. Fix for now: `make sensord GPIOD_LIBS=-lgpiod`, without installing
another package. Recorded in `CLAUDE.md` as a README/Makefile item (J4).

**My judgment:** Next time, I would first make sure the Pi is on the same
Wi-Fi network, and make sure the agent knows which OS the Pi is running. The
Makefile should keep the fallback to `-lgpiod` instead of failing when
`pkg-config` is missing.

---

## Episode 4: Beams alternating blocked/clear, and "door=open"

**What I saw:** in the live log the beams kept flipping between BLOCKED and
CLEAR, and episodes said `door=open` while I held the door switch closed.

**What the agent did:** measured instead of guessing. From the log: beam_lo
was blocked 278 s and clear 34 s (median clear about 0.1 s); beam_hi blocked
171 s, clear 1.4 s; flicker came in bursts, then long steady `blocked`.
Cole's 2026-12-03 bench logs instead started `clear` with one clean edge per
block. It suggested the beams were not aligned (resting at `blocked`), and
said this was an inference to confirm with a face-to-face test.

For the door, the log had 34 clean door edges, so the switch worked. The
classifier rule (`classifier.h`) is that `door=open` means "open at any
point in the episode". The long, timed-out episodes spanned times I had
opened the door, and once I held it closed for a whole episode it said
`door=closed` (#31 to #33).

**Episode #46 (not pet-sized):** beam_hi was blocked 51 ms after beam_lo and
stayed blocked about 40 s, so `both=14247ms` and the episode hit the 30 s
limit (`TIMED-OUT`, labeled `uncertain`).

**Outcome:** after I aligned the beams, lower-only blocks gave `pet-sized`
(#58 to #63, #65), both together gave `human-sized` (#66, #67), and upper
only gave `uncertain` (#64), all matching the rules. beam_hi still flickers
in 2 to 5 ms bursts, which I noted for Cole's mounting (C1).

**My judgment:** I learned to follow the log by reading it several times and
talking myself through the chain of events. The 30 s timeout is the right
choice: a person standing right in a beam's path for 30 seconds is rare. The
beams should be solidly mounted, so no debounce is needed.

---

## Episode 5: "What haven't I tested?", and scripted fault injection

**Date:** 2026-12-06. **Commits:** 2a73ba3 (evidence), DESIGN.md J1 status.

**What I asked:** after J1 looked done, I asked the agent what I had not
tested yet.

**What the agent said:** four behaviors had never run at all: the backoff
reset after 60 s of running, the 30 s cap, the SIGKILL of a failed worker
that does not exit, and the `socketpair`/`fork` retry. Others had run only
in simulation: repeated failures with a real worker, and a degraded episode
with real beams. And no check covered leaks over many restarts, which
matters for the 48-hour run. It admitted it had left the **60 s reset** out
of its earlier list of gaps (episode 1), even though neither live kill
could have exercised it (both were first failures, which use 0.5 s anyway).

**What it did:** wrote `evidence/hub-j1-stress-2026-12-06.sh` and ran it on
the Pi with no hand actions:
1. held GPIO22 busy with `gpiomon`, so every beam_hi worker failed with
   `code=2 fatal`, then released it;
2. used a stand-in worker that closes its socket but keeps running;
3. killed every `sensord` process every 0.25 s for 150 s, then checked the
   hub's `/proc/<pid>/fd`, children, zombies, and VmRSS, waited 65 s, and
   killed beam_hi once more.

**Real output it checked:**

```
beam_hi: 500 1000 2000 4000 8000 16000 30000 30000 30000 30000 500
worker beam_lo gen=1 still running 3006ms after failing; SIGKILL
baseline:    fds=7 children=3 zombies=0 rss=1600 kB
after churn: fds=7 children=3 zombies=0 rss=1600 kB workers=3
restart-scheduled beam_hi after gen=11 backoff=500ms
```

All four behaviors worked, and nothing leaked over 31 restarts.

**New findings:**
- After a long fault, recovery can take up to 30 s: the line was released at
  18:17:52, but beam_hi only came back at 18:18:04 because the hub was in a
  16 s wait. This goes in `EVALUATION.md` next to the 10 s target.
- The busy-line failure is logged only as `code=2`, which is unreadable
  (J3).

**Still not covered:** the `socketpair`/`fork` retry, a degraded episode
with real beams, and unplugging a sensor.

**My judgment:** 30 s may be extreme, but by the time the wait reaches 30 s,
the earlier retries have already failed, so it is almost certainly a
hardware problem. It was not right to trust the agent's first list of gaps:
the 60 s reset should not have been left out, because we need to check every
corner case.

---

## Episode 6: J2 health reports, from the roadmap to a five-hour run

**Date:** 2026-12-06. **Branch:** `j2-health-reports`, pushed to GitHub
but not merged to main (I wanted J2 kept separate from J1). **Commits:**
bc2fed7 (code and tests), 8c246ea (evidence), fac1d37 (docs and this log),
plus the commit that expanded this episode.

### 1. What I asked

Right after J1 was pushed I said "start J2". J2 in `DESIGN.md` section 9:
the soak needs a log line at least hourly with liveness, memory, and
cumulative event counts, but the hub only printed totals once, in the final
`hub stop` line.

### 2. What the agent built

In `src/hub/hub.c`:

- **`-R secs`**: the report interval, 1 to 3600, default 900 (15 min). Bad
  values (`0`, `3601`, `abc`, `5x`, empty) print
  `hub: -R must be 1-3600 seconds` and exit 2.
- **When reports happen:** 5 s after start (so even a short run shows one),
  then every `-R` seconds, and once more just before `hub stopping`, so
  the log ends with the final state. The check sits in the main loop next
  to J1's `supervise()`, so it never blocks reading the workers.
- **`health hub` line:** uptime, the hub's own RSS and CPU time, workers
  up, total restarts, episodes per label (`human`, `pet`, `brief`,
  `uncertain`) and how many were degraded, and the ordering module's
  counters (applied, timing faults, invalidations, discards, failures,
  overflows).
- **One `health <sensor>` line per worker:** up or down, gen, pid, restart
  count, time since its last `PROGRESS`, RSS, CPU, readings, and the
  worker's own edges, lost edges, and resyncs.
- **`proc_usage()`** reads `VmRSS` from `/proc/<pid>/status` and
  `utime + stime` from `/proc/<pid>/stat`. It starts parsing `stat` after
  the **last** `)` because the process name can contain spaces or
  parentheses. If a file can't be read (a worker that just exited), it logs
  `?` instead of failing.
- **Counters across restarts:** a restarted worker starts its counters at
  zero, so the hub keeps a running base per sensor and adds the old
  worker's last numbers when it starts a new one. That way `edges` in a
  report never goes backwards after a restart.

### 3. Tests, and two mistakes the agent fixed before running them

New in `src/hub/test_hub.c`:

- `test_health_reports()`: runs the hub with `-R 1`, sends one both-beam
  pass, and checks the report says `episodes=1 human=1 pet=0 brief=0
  uncertain=0 degraded=0` and `readings=3 edges=2` per beam. Then it kills
  beam_hi and checks the next report shows `up gen=2`, the **new** pid,
  `restart_count=1`, and `restarts_total=1`. Last, it checks the line just
  before `hub stopping` is a `health door` line (the final report) and that
  no report appears after it.
- `test_bad_report_interval()`: the five bad `-R` values above.
- Every other test runs the hub with `-R 3600`, so their logs don't change.

Before the first run, the agent caught its own mistakes: the new test
called `after_stopping()` before it was declared, and its first check for
the final report was too weak. It only compared the **first** `health door`
line with `hub stopping`, which would pass even with no final report. It
was replaced by checking the line just before `hub stopping`, with a guard
against a missing line.

**Result on the Pi:** 154 checks, 0 failed; `make asan` clean (exit 0);
the same 154 passed in 3 more repeat runs (checking for timing flakiness).

### 4. First live run: the report caught a flood (debugging loop)

A 36 s run on my Pi with `-R 10`. The script killed the beam_hi worker on
purpose at 22 s. The reports showed the kill correctly:

```
health beam_hi down gen=4 pid=0 restart_count=3 ...
health beam_hi up gen=5 pid=4733 restart_count=4 ...
```

But they also showed `restarts_total=3` in the **first** report, 5 s in,
before any kill. The agent read the log:

```
worker-error beam_lo gen=1 code=5          (106 of these, 90 in one second)
worker-failed door gen=1 reason=overflow
worker-failed beam_hi gen=1 reason=overflow
worker-failed beam_lo gen=1 reason=timing
hub stop: episodes=2 readings_applied=1114 timing_faults=93 ... restarts=8
```

beam_lo was flooding: about 400 edges in under half a second, twice. The
hub's 256-reading ordering queue filled, and the overflow rule in
`order.c` then dropped the workers holding the ordering back, which were
the **quiet, healthy** door and beam_hi. Of the 8 restarts, 7 came from the
flood and 1 from the planned kill. The agent said this was not a J2 bug:
J2 is what made it visible. To check whether the beam was still flapping it
counted raw edges with the hub stopped: `GPIO17: 0 edges in 5 s` (same for
22 and 27).

I told it the beams "aren't attached to anything, so they might've shifted
a little." It agreed that fits a half-aligned receiver, and I added that my
Pi is the portable demo unit and Cole's mounted Pi runs the soak. So the
risk moved from "fix now" to "raise with Cole": a bumped or dirty beam
during the 48 hours could cause the same chain reaction.

### 5. The long run

I chose to run it on my Pi. The agent committed the code first (bc2fed7),
checked the Pi's sources matched the commit by checksum, rebuilt, and
started the hub detached (`setsid -f`) with the default 15 minutes, as the
soak would. A `RUN-INFO.txt` next to the log recorded the commit and
command. I checked in once ("is J2 running?"), and when I came back it had
run 4 h 53 min:

```
health hub uptime=5s     rss=1600kB cpu=0ms    workers_up=3/3 restarts_total=0 ...
health hub uptime=17593s rss=1600kB cpu=2800ms workers_up=3/3 restarts_total=0 ... overflows=0
```

- 21 reports, 900.03 to 900.08 s apart.
- **RSS identical in all 21:** hub 1600 kB, workers 1568 to 1600 kB. No
  leak over five hours.
- Hub CPU 2.8 s total (about 0.016% of a core).
- No restarts, failures, or overflows. The beams rested `blocked`, so the
  3 episodes were `uncertain DEGRADED TIMED-OUT`, which matched the
  report's `uncertain=3 degraded=3`.
- SIGTERM gave a final report, every worker `bye` with `status=0`, and
  `hub stop`.

### 6. What I verified myself vs. took from the agent

- The test counts and the run's report lines are copied from real output
  on the Pi; both logs are in `evidence/` unchanged, with checksums.
- While writing the evidence note the agent first counted all 8 restarts
  in the short run as flood restarts. It caught that one was its own planned
  kill and corrected the note before this episode was written.
- Pushing: I asked to push the branch after the run; it went to
  `origin/j2-health-reports`, not main.

### 7. Still not covered

- A worker exiting **while** the hub reads its `/proc` files. The code
  logs `?`, but no test forces that timing.
- The long run was on a quiet bench, not a busy doorway: it shows no leak
  when idle, not under heavy traffic. The 48-hour soak on Cole's Pi is the
  real test.

### 8. Open questions this left (for Cole and for J3)

- Should a queue overflow drop the quiet workers? `order.c` has tests for
  both dropping the laggard and dropping the flooder. In this flood it
  dropped the laggards, the healthy sensors.
- Why did beam_lo produce 92 timing faults (edges stamped before its own
  earlier progress promise) during the flood? Worth a look in `sensord`.
- The 106 identical `code=5` lines are J3 work: name the error code, and
  limit repeated lines so they don't bury the log.

**My judgment:** Keep dropping the quiet workers: that lets the flooding
sensor keep sending its data. Also, 400 edges in half a second is unlikely
in real use and was most likely a glitch. 15 minutes is the right default.
An hour is far too long for a system that could fail and is not yet as well
tested as hardware used in real products. The health report does not need a
louder overflow warning, because overflows should not happen.

---

## Episode 7: J3 readable errors and log retention, and a finding in the ordering rules

**Date:** 2026-12-06 to 07. **Branch:** `j3-errors-retention`, built on
J2. **Commits:** 09668b2 (errors and rotation), 21e3414 (docs and live
evidence), fc14f36 (repeat collapsing and disk space), 49706a0 (docs), and
the commit that adds this episode.

### 1. What I asked, and what I decided

After J2, I asked "what is J3?", then "start J3". The roadmap
(`DESIGN.md` section 9) asked for one readable line for a missing worker,
a busy GPIO line, and a bad `-P`; a check of each HELLO's pid and GPIO; and
a log retention policy that never deletes required evidence.

The agent picked the retention policy itself and said so up front:
**split the log at a size limit, never delete or overwrite.** It noted the
roadmap's example ("keep a fixed number") would eventually delete old
files, which could include a soak log.

### 2. What was built (first pass)

In `src/hub/hub.c`:

- **Missing worker:** the child sends `errno` back to the hub on a
  close-on-exec pipe if `execv()` fails (a successful exec closes the pipe,
  so the hub reads end-of-file). The log gets `worker-exec-failed beam_lo
  gen=1: cannot run worker program ./no-such-worker: No such file or
  directory`, and the terminal gets one line saying how to fix it. Before:
  only `status=127`.
- **Error codes named:** `code=2 fatal: GPIO22 line request refused: line
  busy (sensortest, gpiomon, or another hub running?) or no permission`.
  `code=2 fatal` stays unchanged so old searches still match.
- **`-P` checked:** 1 to 1500 ms, refused with one line and exit 2 before
  anything starts. The upper limit is the agent's: workers slower than half
  the 3 s stall timeout could be killed as stalled.
- **HELLO pid and GPIO checked** against what the hub started; a mismatch
  is logged as `hello-mismatch` and handled as a protocol error.
- **Rotation (`-S` KiB, default 16 MiB):** before a line would pass the
  limit, `fsync`, then `link()` the log to the first free `hub.log.N`
  (`link()` fails instead of overwriting), remove the old name, `fsync` the
  directory, and open a new 0600 log whose first line is
  `log-continued from hub.log.N`.

### 3. Debugging loop: three of the agent's own mistakes, caught by tests

1. **Tests didn't run the new code.** The first Pi run still said 154
   checks. The agent's `rsync --exclude 'hub'` (meant for the binary) also
   skipped the whole `src/hub` folder. It checked file checksums on both
   machines and forced a rebuild.
2. **Time went backwards across files.** `test_log_rotation()` failed
   `back == 0`: the line that triggered a rotation was timestamped before
   the `log-continued` line, but written after it. Fix: format the line
   again after rotating (`va_copy`).
3. **ASan build failed** on a gcc truncation warning (`char p_ms[16]` for
   `%lu`); widened to 24.

Then: classifier 622, sensord 182, hub 1296 + 283 checks, under ASan and
in 3 repeat runs.

### 4. Live checks on my Pi (scripted, `evidence/hub-j3-live-2026-12-06/`)

`j3live.sh` ran the real hub and real workers: `-w ./no-such-worker`,
GPIO22 held by `gpiomon`, four bad `-P` values, and `-S 2 -R 1` for 12 s.
Each fault gave one readable line, and the 2 KiB run rotated 6 times:
72 lines, 72 unique, never backwards, every health report complete across
file boundaries, every file 0600. The agent ran the script a second time
with its output going to a file, so `console.txt` is a copy of real output,
not something retyped.

### 5. "What do you recommend?", and the second pass

I asked what J3 still didn't do. The agent named two gaps: repeated
identical error lines (the 106 `code=5` lines from the J2 flood), and
disk use, since nothing is ever deleted. Its advice: collapse repeated
**error** lines but never limit **reading** lines (they are evidence),
show free disk space and warn instead of deleting, and skip a 7-day
deletion rule. It pointed out most of the flood's 171 KB was readings, so
the real fix for floods is mounting the beams (Cole's C1). I said add both.

- A non-fatal error repeated within 1 s is logged once, then as one line:
  `worker-error beam_lo gen=1 code=5 repeated 9 more times in the last
  1031ms`. Fatal errors are always logged in full.
- Every `health hub` line has `disk_free=`, and below `-F` MB (default 200)
  each report adds a `low-disk` line saying to move or delete old logs by
  hand. Live: `disk_free=118055MB`, matching `df`'s 112587 MiB.

### 6. The finding (a question for Cole, not fixed)

The first version of `test_repeated_errors()` sent a repeated edge right
after the worker's `INITIAL` reading. Instead of a `code=5` line, the log
showed:

```
reading beam_lo gen=1 seq=3 resync unknown t=23417.041779818
timing-fault beam_lo gen=1 seq=3 ... promise=23417.041842448 ... affects_results=yes
worker-failed beam_lo gen=1 reason=timing
```

`sensord` stamps the `RESYNC unknown` at its last good edge. After a quiet
period that is older than the progress promise it already sent, so the
ordering module calls it a timing fault and drops the worker. The agent
connected this to the J2 flood, where beam_lo failed with
`reason=timing` and 92 timing faults. It changed the test to send each
lost edge right after a fresh edge (one `write()` of 3 records), and wrote
the finding and two possible fixes in `DESIGN.md` (J3 status) instead of
changing `sensord` or `order.c`, since both are part of the ordering
contract Cole and I share.

### 7. Results and what is not covered

- Hub process tests: 331 checks, 0 failed, under ASan too, and in 3 repeat
  runs.
- Not covered: a test where `link()` fails; a live flood with repeat
  collapsing (SIMULATED only); a HELLO mismatch from a real worker
  (SIMULATED only).

**My judgment:** Old logs should be deleted at some point, for example after
a week. For the scope of this project, though, our devices have enough
storage for all the logs. Keep 1500 ms as the `-P` limit. For the RESYNC
problem I would pick changing `sensord` to stamp the unknown at the time it
noticed the lost edges, because it is simpler and stops the restarts. The
48-hour soak confirmed the problem: 12 of its 13 restarts.

---

## Episode 8: J4 build and README, and merging J2 to J4 into main around Cole's work

**Date:** 2026-12-06 to 07. **Commits:** c33fd9a (J2 merge), 9cf7339 (J3
merge), 7aacca5 (Makefile and README), fb52406 (J4 docs and evidence),
98d0916 (J4 merge).

### 1. Merging J2 and J3: Cole had pushed in the meantime

I asked the agent to "send J2" and then J3. Before merging it fetched
GitHub and found main had moved: Cole had pushed five commits (C1 to C4:
mounting, accuracy trials, edge vs. polling timing, door debounce). So J2
was no longer a fast-forward. The merge conflicted in `CLAUDE.md` and
`DESIGN.md` only, on status lines that both of us had edited, for example:

- Cole: "all three sensors are installed at the doorway (C1)"
- Me: "writes periodic health reports (J2)"

The agent compared each side with the common base word by word and kept
both changes on every line, e.g. `DESIGN.md` now says the sensors are
installed **and** lists health reports, and keeps his "27 of 30 correct"
next to my 4 h 53 min run. It then built and tested the merged tree on the
Pi **before** committing (classifier 622, sensord 182, hub 1296 + 154
checks for J2, + 331 for J3, under ASan too), and only then pushed. J3
conflicted on the same lines and was resolved the same way.

### 2. What I asked for J4, and what was built

"Let's make J4." The roadmap: a top-level `Makefile` (`make`, `make test`,
`make asan`) and a `README.md` that takes a TA from a clean Pi to the
running system.

- **`Makefile`:** `make`, `make test`, `make asan`, `make hwtest`,
  `make run` (options through `HUB_ARGS`), `make clean`. Each target runs
  the existing component Makefiles; nothing was rewritten. The optional
  spec targets `memcheck`, `soakcheck`, and `deploy` were left out.
- **The `pkg-config` problem from episode 3, fixed:** the `sensord` and
  `sensortest` Makefiles now use
  `$(or $(shell pkg-config --libs libgpiod 2>/dev/null),-lgpiod)`, so a
  Pi without `pkg-config` still links. `sensortest`'s Makefile is Cole's;
  the change is one line and I need to tell him.
- **`README.md`:** OS (Debian 13, because Debian 12 ships libgpiod v1),
  wiring, packages, the `gpio` group, build and tests, running (also
  detached with `setsid`), hub options, reading the log, troubleshooting,
  and the repository layout.

Before writing it, the agent checked the Pi instead of guessing: Debian
13, libgpiod 2.2.1, `build-essential libgpiod-dev gpiod` installed, **no
`pkg-config` and no `git`**, `/dev/gpiochip0` owned by `root:gpio`.

### 3. How it was checked

The done-when is "following the README word for word builds and starts
the hub". Since the Pi has no `git`, the agent exported the commit with
`git archive` into an empty folder (no old binaries or logs), and a script
(`j4fresh.sh`) ran README sections 3 to 5 in order:

```
make exit=0
make test: all passed
make asan: all passed        (622, 182, 1296, 331 checks, 0 failed)
ACTUAL HARDWARE smoke test passed
make run exit=0              (hub start, health reports, hub stop)
```

All of this ran **without `pkg-config`**, which proves the fallback. The
`make run` log ended with `workers_up=0/3` and `restart of door
cancelled: hub stopping`: Ctrl+C reaches the workers too (same process
group), the known behavior from the J1 live session, and nothing was left
running. Evidence: `evidence/j4-fresh-build-2026-12-07/`.

### 4. What the agent got wrong or could not check

- **One wiring detail is inferred.** The README describes each beam
  divider as "receiver signal, 100 kΩ, GPIO pin, 100 kΩ, ground". The
  repo only says "two 100 kΩ resistors as a voltage divider". The agent
  said so and told me to check it against the board; the README also does
  not say which Pi pins power the sensors.
- First draft listed a `cole/` folder that does not exist; it caught that
  with `ls` and fixed the table.
- The J4 merge command first failed (`git merge` has no `--author`
  option) and nothing was merged; it redid it as merge, then commit, and
  checked the merged tree was identical to the tested branch before
  pushing.
- Not covered: a freshly installed OS, Raspberry Pi OS, and a non-root
  user in the `gpio` group.

**My judgment:** A fresh copy on a separate computer is a fair test: the
Makefile only needs the files to run, not git. The README's wiring
description matches my board. Changing Cole's `sensortest` Makefile was
fine, because it doesn't change how the program runs, just how easy it is
to get set up.

---

## Episode 9: Review of Cole's work: the RESYNC timestamp in `sensord`

**Date:** 2026-12-09. **Reviewed:** `process_edges()` in
`src/sensord/sensord.c` (Cole's worker) against his 48-hour soak log
(`evidence/soak-20261206-210244/hub.log`).

**What I found:** when the worker notices a missed edge, it sends
`RESYNC unknown` stamped at `last_good_ns`, the last edge it was sure of:

```c
if ((gap || repeat) && w.state != CLS_UNKNOWN) {
    push_reading(w.last_good_ns, CLS_UNKNOWN, DM_RESYNC, ev[i].seqno);
```

After a quiet period that time is older than the progress promise the
worker already sent, so the hub reports a timing fault and restarts the
worker. `DESIGN.md` section 3 says this was known when it was written
("lost edges usually become a hub timing fault and often a restart"). In
the soak, all 13 timing faults were RESYNC readings; 12 of them restarted a
worker (12 of the 13 restarts), and 9 invalidated episodes that had already
been decided. For example:

```
23:52:30.713 reading beam_hi gen=3 seq=44022 resync unknown t=36155.860673452 rx=44959.374946907
23:52:30.713 timing-fault beam_hi gen=3 seq=44022 t=36155.860673452 promise=44959.326870788 ...
23:52:30.713 worker-failed beam_hi gen=3 reason=timing unknown_from=44959.235333951 kill=yes
```

**What I asked Cole:** In `process_edges()`, the RESYNC unknown is stamped
at `last_good_ns`. DESIGN.md says you knew this would usually cause a
timing fault and a restart. In the soak it caused 12 of the 13 restarts,
and 9 times it threw out episodes that were already decided. Was keeping
the exact timestamp worth restarting a sensor every time? Would stamping it
at the time the loss was detected be good enough?

**Cole's answer** (2026-12-09, his words):

> I used last_good_ns because when we detect a missed edge, we can only
> know the sensor state was reliable through the last good reading. we dont
> know exactly when the missed edge happened. if we stamp RESYNC at
> detection time then the hub can leave earlier episodes marked valid even
> when they may have used stale sensor state. I think preserving that
> uncertainty was worth it, but the soak showed that restarting the worker
> was too heavy. If we revisit it, id keep the last good timestamp as the
> start of the uncertain period, give the hub a way to flag affected
> episodes, and let the worker resync without restarting when it can
> establish the current state again. for this submission id document the
> behavior and keep the version we tested.

**What changed:** no code. For this submission the tested behavior stays
and is documented (`EVALUATION.md` Limitations, `DESIGN.md`). Cole's
proposed later fix keeps the last good timestamp, flags the affected
episodes, and resyncs without a restart.

**My judgment:** I would pick stamping the unknown at the time the loss was
detected, because it is simpler and stops the restarts (see Episode 7).

---

## Episode 10: Rejected diff: deleting logs older than a week

**Date:** 2026-12-09. **Not applied:** `src/hub/hub.c` is unchanged. The
full diff is kept in `jonah/rejected-keep-days.diff`.

**Background:** in J3 (Episode 7) the agent recommended never deleting a
log, and I agreed. In my Episode 7 judgment I said old logs should be
deleted at some point, for example after a week. To decide that properly,
I asked the agent to write it.

**What the agent proposed:** a `-K days` option for the hub, off by
default. At startup and after each rotation, `prune_logs()` deletes
rotated logs (`hub.log.N`) last written more than that many days ago,
never the current log, and logs each deletion:

```c
cutoff = time(NULL) - (time_t)keep_days * 86400;
...
if (lstat(path, &st) < 0 || !S_ISREG(st.st_mode) || st.st_mtime >= cutoff)
        continue;
if (unlink(path) == 0)
        logf_("log-deleted %s (older than %u days)", path, keep_days);
```

It compiled cleanly (`-Wall -Wextra -Werror -fsyntax-only` on the Mac);
it was not run or tested.

**What a review of it found:** it permanently deletes evidence the spec
requires (raw soak logs); it undoes the J3 rule in `DESIGN.md` section 4
that the hub never deletes a log; it judges age by the file's modified
time, which copying a file can change; it has no test; and it would land
on submission day, after the 48-hour soak ran on the code without it.

**Decision: rejected.**

**My judgment:** I rejected deleting logs after a week because of the
scope of the project and because I did not want to lose data. In a
commercial product that would most likely be the right choice, but our
logs are small (the 48-hour soak made 494 KiB), so I decided everything
should be kept.
