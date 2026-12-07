# Doorway monitor: top-level build. Each component keeps its own Makefile;
# this one runs them in order. See README.md.
#
#   make          build everything (needs libgpiod v2: the Pi)
#   make test     every automated test; the last one (sensortest) uses the
#                 real GPIO lines, so run it on the Pi with the monitor stopped
#   make asan     the same tests under ASan + UBSan
#   make hwtest   hardware smoke test of the sensor workers (Pi, lines free)
#   make run      start the monitor in src/hub (Ctrl+C to stop), log in
#                 src/hub/hub.log; extra hub options: make run HUB_ARGS='-R 60'
#   make clean    remove build outputs (never logs)
#
# No pkg-config? The component Makefiles fall back to -lgpiod.

# Pure C first (they build anywhere), then the ones that need libgpiod.
PURE  := src/classifier
GPIOD := src/sensord src/hub tools/sensortest

HUB_ARGS ?=

.PHONY: all test asan hwtest run clean

all:
	$(MAKE) -C src/classifier
	$(MAKE) -C src/sensord
	$(MAKE) -C src/hub
	$(MAKE) -C tools/sensortest

# The sensortest smoke test always runs its ASan build.
test:
	$(MAKE) -C src/classifier test
	$(MAKE) -C src/sensord test
	$(MAKE) -C src/hub test
	$(MAKE) -C tools/sensortest test
	@echo "make test: all passed"

asan:
	$(MAKE) -C src/classifier asan
	$(MAKE) -C src/sensord asan
	$(MAKE) -C src/hub asan
	$(MAKE) -C tools/sensortest test
	@echo "make asan: all passed"

hwtest:
	$(MAKE) -C src/sensord hwtest

run: all
	cd src/hub && ./hub -w ../sensord/sensord $(HUB_ARGS)

clean:
	for d in $(PURE) $(GPIOD); do $(MAKE) -C $$d clean || exit 1; done
