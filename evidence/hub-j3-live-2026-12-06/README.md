# Hub readable startup errors and log rotation (J3), live checks, 2026-12-06

**Live runs of the real hub with the real `sensord` workers on the real GPIO
lines, on Jonah's portable Raspberry Pi 5** (DietPi, Debian 13, kernel
6.18.50+rpt-rpi-2712, gcc 14.2.0, libgpiod 2.2.1; beams loose, not
mounted). No replayed, synthetic, or simulated readings. The faults were
injected by `j3live.sh` (saved here unchanged; run on the Pi as
`bash /root/j3live.sh`), with no hand actions. These are short checks of
error messages and rotation, not accuracy or soak evidence.

Hub built from the `j3-errors-retention` branch: sections 1 to 4 from
commit 09668b2, section 5 from the commit that adds it. The files here are unchanged copies of what the script and the hub
wrote in the run at 23:52:26 to 23:52:46 UTC; `console.txt` is the script's
own output. The script was run once before (23:51:57) with the same results;
that run's files were replaced by this one.

## 1. Worker program missing (`-w ./no-such-worker`)

Before J3 the log only said `status=127`. Now (`missing.log`,
`missing.stderr`):

- One line on stderr when the hub runs in a terminal:
  `hub: cannot run worker program ./no-such-worker: No such file or
  directory (build it: make -C src/sensord sensord; or pass -w); retrying
  with backoff, see /root/j3-live/missing.log`
- One log line per attempt, right after `worker-started`:
  `worker-exec-failed beam_lo gen=1: cannot run worker program
  ./no-such-worker: No such file or directory`, then the usual
  `status=127`, failure, and backoff restart (J1).

## 2. GPIO22 held busy by `gpiomon`

Before J3 the log said `worker-error beam_hi gen=1 code=2 fatal` (as in
`evidence/hub-j1-stress-2026-12-06-busy-line.log`). Now (`busy.log`):

```
worker-error beam_hi gen=1 code=2 fatal: GPIO22 line request refused: line busy (sensortest, gpiomon, or another hub running?) or no permission
```

`code=2 fatal` is kept unchanged so earlier searches still match. beam_lo
and door ran normally (`initial` readings); beam_hi failed 4 times in 4 s
(restart waits of 0.5, 1, and 2 s; a 4 s wait was pending when the hub
was stopped), while the line stayed busy. The
worker's own message (`request failed (line busy or no permission?)`) went
to the hub's stderr (`busy.stderr`), as before.

## 3. Bad `-P` values

Before J3 the hub passed `-P` to every worker unchecked, and every worker
exited with status 2. Now `-P 0`, `1501`, `abc`, and an empty value each
print one line and exit 2 before anything starts (no log file is created):

```
hub: -P must be 1-1500 ms (at most half the 3000 ms stall timeout)
```

The upper limit is new: a worker reporting progress less often than every
1.5 s could be declared stalled by the 3 s timeout between two messages.

## 4. Rotation with real workers (`-S 2 -R 1`, 12 s)

With a 2 KiB limit and a report every second, the log rotated 6 times
(`rot.log.1` to `rot.log.6`, then the live `rot.log`):

- Every file is 0600 and at most 2048 bytes.
- Each new file's first line names the previous file:
  `log-continued from /root/j3-live/rot.log.2 (rotated at 2048 bytes)`.
- Read in order (`.1` to `.6`, then `rot.log`): 72 lines, 72 unique (none
  repeated), monotonic time never goes back, the first line is `hub start`
  and the last is `hub stop`, and every one of the 12 health reports has
  all 3 sensor lines (36), so no line was lost at a file boundary.

## 5. Free disk space and the low-disk warning (`j3disk.sh`)

Added after sections 1 to 4, in a second short run at 00:01:21 to 00:01:25
UTC on 2026-12-07 (`disk.log`, `console-disk.txt`, script `j3disk.sh`).
`-R 1 -F 1048576` sets the warning level to 1 TB so it must fire:

- Every `health hub` line has `disk_free=118055MB` (MB = 10^6 bytes),
  which matches `df`'s 112587 MiB.
- Each of the 4 reports is followed by
  `low-disk 118055MB free for /root/j3-live/disk.log, below the 1048576MB
  warning level; the hub never deletes logs: move or delete old
  /root/j3-live/disk.log.N files by hand`.

## Not covered

- Rotation when `link()` fails (for example a file system without hard
  links): the code turns rotation off and keeps writing to the same file,
  but no test causes that.
- A real HELLO with the wrong pid or GPIO: only the SIMULATED test
  (`test_hello_mismatch()` in `src/hub/test_hub.c`) checks it, by
  starting the worker from a shell that does not `exec` it.
- Collapsing repeated error lines (one full line, then one `repeated N
  more times` line per second) is tested only with SIMULATED workers
  (`test_repeated_errors()`); a live flood like the J2 one has not been
  run again with it.
