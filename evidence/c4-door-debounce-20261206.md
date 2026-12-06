# C4: door switch debounce, 2026-12-06

Live test of the installed door switch (GPIO27, existing wiring), moved by hand. Each run: five normal open/close cycles, a pause, wiggling near the switch point, then holding the door open.

| Run | Command | Raw file (unchanged) |
|---|---|---|
| Raw, debounce off | `gpiomon --banner -c gpiochip0 -b pull-up -F '%S %E' 27` | [c4-raw-20261206-162751.log](c4-raw-20261206-162751.log) |
| Filtered, production 50 ms kernel debounce | `sensortest <log>` | [c4-filtered-20261206-162936.log](c4-filtered-20261206-162936.log) |

[c4-filtered-20261206-162926.log](c4-filtered-20261206-162926.log) is a start stopped after about 2 s, with no door changes. It is kept but **excluded from all results**.

**The runs used separate door movements.** Their counts and times cannot be matched to each other.

## Results

| | Raw | Filtered |
|---|---|---|
| Normal cycles: transitions | 20 | 10 |
| Pause before wiggle: transitions | 1 (unexplained, below) | 0 |
| Wiggle, including the final open: transitions | 77 | 45 |
| Wiggle: opening / closing | 39 / 38 | 23 / 22 |
| Wiggle: states shorter than 50 ms | 38 | 0 |
| Shortest time between any two transitions | 0.009 ms | 80.0 ms |

- **Stable changes register with the filter on.** The filtered run started closed and logged all five cycles, as exactly ten alternating transitions.
- **Final held-open state:** the last door line is `open`, followed by 12.4 s with no door change until the stop. `sensortest` does not re-read the door when it stops, so this rests on no closing being logged.
- **Raw flickers:** all 24 raw closings (5 normal, 19 wiggle) logged falling, rising, falling: closed for 0.020 to 0.023 ms, open for 0.009 to 0.012 ms, then closed. That is two short states per closing. No opening flickered.
- **Timestamps:** all 55 filtered times are 10 to 29 µs after a multiple of 4 ms, the kernel's timer tick (CONFIG_HZ=250). None of the 98 raw times are within 100 µs after one. This supports the assumption in `DESIGN.md` that a timer stamps debounced changes, but does not give the delay.

## REPLAY of the raw trace through polling-mode debounce (not a live result)

The raw run's changes were fed through the software debounce rules of `sensortest -p`, reimplemented in a script, with ideal 10 ms checks at 1000 different starting offsets. This is **not** the kernel debounce the product uses.

- Every offset reported 49 changes: the raw trace's 25 openings and 24 closings, with none of the 48 short states.
- Changes were reported 50 to 60 ms after the first raw edge (mean 55 ms): the 50 ms wait plus up to 10 ms until the first check.
- The flickers are so short that 10 ms checks would rarely see them at all, so this is a weak test of the debounce itself.

## Limits and what is missing

- **The kernel filter's delay is not measured.** That needs raw and debounced records of the *same* movement, for example the switch also wired to a second GPIO.
- **No specific flicker is shown being suppressed**, for the same reason. The filtered run having no short states is consistent with the filter working.
- **Flicker lengths are gaps between Linux timestamps.** They are nearly identical every time, which is unusual for contact bounce. They may reflect how fast interrupts are handled, so they may not be the real pulse lengths.
- **One unexplained raw record:** a second `falling` at 18332.530, 1.37 s after the fifth close settled, with no `rising` between. At least one opposite change was not recorded as such. `gpiomon` did not log sequence numbers, so we cannot tell whether a record was dropped.
- The raw run does not log its stop, so the length of its final hold is unknown.
- One run per setting; the hub and `sensord` were not part of this test.
