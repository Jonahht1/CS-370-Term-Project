# Doorway monitor (CS 370 term project)

A camera-free Raspberry Pi doorway monitor. Two infrared break-beams at
different heights and a magnetic door switch tell a **person-sized** pass
from a **pet-sized** one. Everything runs on the Pi with no network. Who it
is for and why: `PROBLEM.md`. How it works: `DESIGN.md`. Results:
`EVALUATION.md`.

Team: Cole Rechsteiner and Jonah Tomarchio.

## 1. What you need

- A Raspberry Pi 5 with a 64-bit OS based on **Debian 13 (trixie)**:
  Raspberry Pi OS or DietPi. It needs **libgpiod v2**; Debian 12
  (bookworm) ships v1, which will not build. Tested on DietPi, Debian 13,
  kernel 6.18.50+rpt-rpi-2712, gcc 14.2.0, libgpiod 2.2.1.
- Two IR break-beam sensors (emitter and receiver) and one magnetic reed
  switch, wired as in section 2.

## 2. Wiring

All GPIO numbers are on `/dev/gpiochip0`.

| Sensor | GPIO (header pin) | Pi pull resistor | Reads HIGH / LOW |
|---|---|---|---|
| `beam_lo`, lower IR break-beam receiver | GPIO17 (pin 11) | off | clear / blocked |
| `beam_hi`, upper IR break-beam receiver | GPIO22 (pin 15) | off | clear / blocked |
| `door`, magnetic reed switch | GPIO27 (pin 13) | pull-up | open / closed |

- **The Pi's GPIO pins take 3.3 V and are not 5 V tolerant.** Our beam
  receivers output about 5 V, so each receiver's signal goes through a
  divider of two 100 kΩ resistors (receiver signal, 100 kΩ, GPIO pin,
  100 kΩ, ground), which halves it. Measure the divided signal with a
  multimeter before connecting it. The software turns the Pi's own pull
  resistors off on these two lines.
- The reed switch connects its GPIO pin to ground when the door is closed.
  The software turns on the Pi's internal pull-up for it and a 50 ms
  debounce.
- Mounting (our doorway): lower beam 18 in (46 cm) and upper beam 5 ft 4 in
  (163 cm) above the floor, measured to the center of each lens
  (`evidence/c1-doorway-20261206.md`). Each beam should read **clear** with
  nothing in it.

## 3. Install packages

```
sudo apt-get update
sudo apt-get install -y build-essential libgpiod-dev gpiod
```

`gpiod` provides `gpioinfo` and `gpiomon`, which the hardware tests use.
`pkg-config` is optional: without it the Makefiles link with `-lgpiod`.

To use the GPIO lines without `sudo`, your user must be in the `gpio`
group (`/dev/gpiochip0` is `root:gpio`, mode 0660):
`sudo usermod -aG gpio $USER`, then log out and back in.

## 4. Build and test

From the top of the repository:

```
make          # build the monitor, the sensor worker, sensortest, and tests
make test     # all automated tests
make asan     # the same tests under AddressSanitizer + UBSan
```

`make test` and `make asan` end with `all passed`. What they run:

- `src/classifier`: the activity classifier on hand-written **SYNTHETIC**
  sequences.
- `src/sensord`: the sensor worker with **SIMULATED** GPIO input.
- `src/hub`: the ordering module (**SYNTHETIC**) and the whole monitor
  with **SIMULATED** workers: restarts, health reports, error messages,
  and log rotation.
- `tools/sensortest`: a smoke test on the **real** GPIO lines. Run it with
  the monitor stopped, since only one program can hold a line. Nobody needs
  to touch the sensors.

`make hwtest` is a separate smoke test of the real sensor workers on the
real lines (also with the monitor stopped).

## 5. Run the monitor

```
make run
```

This starts the hub in `src/hub`, which starts one `sensord` worker per
sensor. Stop it with **Ctrl+C**. The same thing by hand:

```
cd src/hub
./hub -w ../sensord/sensord -l hub.log
```

Hub options (pass them through `make run HUB_ARGS='...'`):

| Option | Meaning | Default |
|---|---|---|
| `-w path` | worker program | `../sensord/sensord` |
| `-l file` | log file (appended, created mode 0600) | `hub.log` |
| `-P ms` | how often each worker reports progress, 1-1500 | 200 |
| `-R secs` | health report interval, 1-3600 | 900 (15 min) |
| `-S KiB` | split the log when it reaches this size | 16384 (16 MiB) |
| `-F MB` | warn when free disk space is below this, 0 = never | 200 |

To leave it running after you log out (as for a long run):

```
cd src/hub
setsid -f ./hub -w ../sensord/sensord -l /path/to/run.log
pkill -TERM -x hub      # later: orderly stop
```

## 6. Reading the log

Everything goes to one log (`src/hub/hub.log` by default). It is
owner-only (0600) because it shows when people are home. Each line starts
with the wall-clock time and the hub's monotonic time. Useful lines:

| Line | Meaning |
|---|---|
| `hub start ...` / `hub stop: ...` | start, and an orderly stop with totals |
| `reading beam_lo gen=1 ... edge blocked t=...` | a sensor changed state (`t=` is the kernel's timestamp) |
| `episode #12 human-sized door=open ...` | one classified pass: `human-sized`, `pet-sized`, `brief`, or `uncertain`; `DEGRADED` if a sensor was unavailable |
| `health hub ...` / `health beam_lo ...` | health report every `-R` seconds: uptime, memory, CPU, free disk, restarts, totals |
| `worker-failed ...`, `restart-scheduled ...`, `restarted ...` | a worker failed and was replaced |
| `worker-error ... code=2 fatal: GPIO22 line request refused ...` | a worker error, with its meaning |
| `log-continued from hub.log.3` | first line after the log was split |
| `low-disk ...` | free space is below `-F`; the hub never deletes logs |

**Readable live view.** `tools/hubview/demo.sh` starts the monitor (if
it is not already running) and shows its log as plain, colored events:
sensor names, worker failures and restarts with the measured recovery
time, classified episodes, and a status line from each health report.
Ctrl+C stops the view only; stop the monitor with `pkill -TERM -x hub`.
To watch an existing log: `python3 tools/hubview/hubview.py src/hub/hub.log`.
It only reads the log.

When the log reaches the `-S` size it is renamed to the next free
`hub.log.N` (higher N is newer) and a new `hub.log` starts. **The hub never
deletes or overwrites a log**: move or delete old `hub.log.N` files by
hand. Policy: `DESIGN.md` section 4.

## 7. If something goes wrong

| Symptom | Cause and fix |
|---|---|
| `cannot run worker program ../sensord/sensord` | The worker was not built, or you are not in `src/hub`. Run `make`, or pass `-w`. |
| `line request refused: line busy` | Another program holds that GPIO line, for example `sensortest`, `gpiomon`, or a second hub. Stop it. `gpioinfo -c gpiochip0 17 22 27` shows who holds each line. |
| `Permission denied` on `/dev/gpiochip0` | Add your user to the `gpio` group (section 3), or use `sudo`. |
| A beam always reads `blocked` | The beam is misaligned or unpowered. Episodes then end as `TIMED-OUT` after 30 s. |
| Many `code=5` (edge events lost) lines | A beam is flickering at the edge of alignment. Fix the mounting. |

## 8. Repository layout

| Path | What | Who |
|---|---|---|
| `src/hub/` | the monitor's central process: ordering, classification, logging, supervision, health reports | Cole (first version), Jonah (restart, health, errors, retention) |
| `src/sensord/` | one sensor worker program, run once per sensor | Cole |
| `src/classifier/` | the person/pet classifier (pure C) | Cole |
| `src/common/msg.h` | the worker-to-hub message | Cole |
| `tools/sensortest/` | single-process sensor logger; edge vs. polling comparison (Mechanism B) | Cole |
| `tools/hubview/` | readable live view of the hub log, for demos (Python, display only) | Jonah |
| `tools/beamtest/` | the first single-beam test, kept for reference | Cole |
| `evidence/` | raw logs and notes from every test on the Pi | both |
| `jonah/` | Jonah's PROMPTLOG | Jonah |
| `Makefile`, `README.md` | top-level build and this guide | Jonah |

`CLAUDE.md` has the current status and every component's build and test
commands. Ownership details: `DESIGN.md` section 7.
