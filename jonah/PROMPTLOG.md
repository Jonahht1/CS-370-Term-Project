# PROMPTLOG: Jonah Tomarchio

Annotated episodes from my Claude Code sessions. Each one records what I
asked, what the agent did, what I checked against real output, and what
changed. The raw `.jsonl` transcripts are the full record; quotes here are
short. The spec asks for 6 to 10 episodes, including one revised plan, one
rejected diff, one tool-output debugging loop with real hardware evidence,
and one review of Cole's work. This file covers J1 (worker restart) and J2 (health reports) so far.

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

**My judgment:** _(TODO: is the `test_malformed_message` change a fair
replacement or a weakened test? Why? Would I change the backoff numbers?)_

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

**My judgment:** _(TODO: what this says about where to develop and test
from now on.)_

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

**My judgment:** _(TODO: what I would check first next time; should the
Makefile fail loudly when pkg-config is missing?)_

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

**My judgment:** _(TODO: what I learned about reading the log, and whether
the 30 s timeout or no debounce on the beams is the right choice.)_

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

**My judgment:** _(TODO: is up to 30 s of recovery after a long fault
acceptable for this device, or should the cap be lower? Was it right to
trust the agent's first list of gaps?)_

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

**My judgment:** _(TODO: Is dropping the quiet workers on overflow the
right policy, and what exactly do I ask Cole? Is 15 minutes the right
default when the spec only asks for hourly? Was the agent right that the
flood is "not J2's fault", or should the health report flag it more
loudly, for example with a warning when overflows go up?)_

---

## Still needed in this file

- One **rejected diff** (an agent change I turned down, and why).
- One **review of Cole's work** (what I questioned, his answer, what changed).
- More episodes as J2 to J4 are built, for 6 to 10 in total.
