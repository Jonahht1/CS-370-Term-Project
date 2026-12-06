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

## Episode 6: J2 health reports, and the run that caught a flood

**Date:** 2026-12-06. **Commits:** bc2fed7 (code and tests), plus the
evidence and docs commit on branch `j2-health-reports` (not pushed yet;
I asked to keep J2 separate from main).

**What I asked:** start J2 from `DESIGN.md` section 9, then run it on my Pi
for a few hours.

**What the agent did:** added a `-R secs` option (1 to 3600, default 900), a
first report 5 s after start, and a final one before shutdown. Each report
is a `health hub` line (uptime, RSS and CPU from `/proc`, workers up,
restarts, episodes per label, the ordering counters) and one line per
worker (gen, pid, restart count, progress age, RSS, CPU, readings, edges).
The worker counters are summed across restarts so they do not reset. Tests:
`test_health_reports()` (`-R 1`, counts after a human-sized episode, then a
kill and a check for the new pid, gen 2, and `restart_count=1`) and
`test_bad_report_interval()`.

**What the real output showed, twice:**
1. A 36 s check with `-R 10` on my loose, unmounted beams. The reports went
   `restarts_total=3 -> 6 -> 7 -> 8`. In the log: 106 `code=5` (events
   lost) errors and 92 timing faults from beam_lo, and the queue overflow
   dropped the **healthy** door and beam_hi workers, not beam_lo.
2. A 4 h 53 min run with the default 15 minutes: 21 reports, RSS 1600 kB in
   every one, no restarts, orderly stop.

```
health hub uptime=17593s rss=1600kB cpu=2800ms workers_up=3/3 restarts_total=0 ... overflows=0
```

Both logs and a note are in `evidence/hub-j2-health-2026-12-06.md`.

**What changed because of it:** nothing in the code yet. The flood is
listed as an open question for the soak (the overflow policy in `order.c`
is Cole's area), and the repeated `code=5` lines go to J3.

**Gap the agent named:** the `/proc` read when a worker has just exited
returns `?` in the code, but no test races it on purpose.

**My judgment:** _(TODO: is dropping the quiet workers on overflow the
right policy, and what do I ask Cole? Is 15 minutes the right default when
the spec only needs hourly?)_

---

## Still needed in this file

- One **rejected diff** (an agent change I turned down, and why).
- One **review of Cole's work** (what I questioned, his answer, what changed).
- More episodes as J2 to J4 are built, for 6 to 10 in total.
