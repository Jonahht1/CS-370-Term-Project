# Reflection: Jonah Tomarchio

My part of the project was the hub's supervisor work: automatic worker restart
(J1), health reports (J2), readable errors and log retention (J3), and the
top-level Makefile and README (J4). I used Claude Code for all four. The
episodes are in `jonah/PROMPTLOG.md`.

## Where Claude was most reliable

Claude was most reliable when writing code and tests. Often it would ask how
I felt about going a certain way on how a corner case should be treated,
instead of just picking one. It was also very reliable at testing its own
cases thoroughly and rigorously, even if that meant running something for a
long time. The hub tests grew to 331 checks that pass under ASan, it ran the
whole suite several more times to check for timing flakiness, it wrote a
stress script that killed workers nonstop for 150 s to look for leaks
(Episode 5), and it ran the hub with health reports for 4 h 53 min on my Pi
(Episode 6).

## Where Claude was least reliable on real hardware

Claude was least reliable at finding my Pi, because it runs non-standard
software. It also failed when it assumed tools were installed, such as
`pkg-config`. Without `pkg-config` the real worker could not be built at
all: the Makefile silently got empty link flags and failed with
`undefined reference to gpiod_line_request_get_fd`. We first worked around it
by hand, and in J4 the Makefiles got a fallback to `-lgpiod` (Episodes 3 and
8).

## A mistake Claude made that I caught

I caught Claude assuming my Pi was running standard software. When I first
asked it to connect, it searched the network for Raspberry Pi devices and
found one SSH server at 192.168.10.200, but that server used Dropbear instead
of OpenSSH. Since Raspberry Pi OS uses OpenSSH, it decided the device was
probably not my Pi. I knew the Pi was on and that I had connected to it over
SSH before, so I corrected it, and that led it to check my SSH history, where
it found `ssh root@192.168.10.200`. When it connected, the device itself
reported a Raspberry Pi 5 running DietPi, which ships Dropbear, so the banner
was never evidence that it was not a Pi (Episode 3).

Afterward, every test in this project ran on that Pi, not on my Mac, and the
Pi's setup (DietPi, Debian 13, kernel, compiler and libgpiod versions) is
recorded with every test result and in the README, so nobody has to guess
it again. Next time I would first make sure the Pi is on the same Wi-Fi network
and tell the agent which OS it runs before it starts looking.
