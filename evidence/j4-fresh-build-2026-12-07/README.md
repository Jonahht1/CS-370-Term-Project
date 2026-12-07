# J4: following README.md in a fresh copy on the Pi, 2026-12-07

**Real build and tests on Jonah's Raspberry Pi 5** (DietPi, Debian 13,
kernel 6.18.50+rpt-rpi-2712, gcc 14.2.0, libgpiod 2.2.1, **no
`pkg-config`**), 00:38 to 00:39 UTC. The `make run` step used the real
sensors; the automated tests use SYNTHETIC and SIMULATED input except the
sensortest and hwtest smoke tests, which use the real GPIO lines.

The tree was commit 7aacca5 exported with `git archive` into an empty
folder (`/root/j4-fresh`), so no build outputs or old logs were present.
The Pi has no `git`, so this is a fresh copy, not a `git clone`.
`j4fresh.sh` (saved here unchanged) ran README sections 3 to 5 in order;
the files here are its unchanged output.

| Step (README section) | Command | Result |
|---|---|---|
| 3. Packages | `sudo apt-get update`, `sudo apt-get install -y build-essential libgpiod-dev gpiod` | already installed; no `pkg-config` |
| 4. Build | `make` | exit 0; the real worker linked through the `-lgpiod` fallback |
| 4. Tests | `make test` | exit 0, `make test: all passed` (`j4-test.txt`) |
| 4. ASan | `make asan` | exit 0: classifier 622, sensord 182, hub 1296 and 331 checks, 0 failed; `make asan: all passed` (`j4-asan.txt`) |
| 4. Hardware | `make hwtest` | exit 0, `ACTUAL HARDWARE smoke test passed` (`j4-hwtest.txt`) |
| 5. Run | `make run HUB_ARGS='-R 2'`, Ctrl+C (SIGINT to the process group) after 6 s | exit 0; `hub start`, health reports every 2 s, `hub stop` (`j4-run.txt`, `j4-run-hub.log`, mode 0600) |

Ctrl+C reaches the workers as well as the hub (same process group), so they
said BYE first and the last report shows `workers_up=0/3` and
`restart of door cancelled: hub stopping`. This is the known Ctrl+C
behavior from `evidence/hub-j1-live-session-2026-12-06.md`; no restart
started and nothing was left running.

Not covered: a Pi with a fresh OS install (the packages were already
there), Raspberry Pi OS (only DietPi was tested), and running as a normal
user in the `gpio` group (only root).
