# Three-sensor doorway test (libgpiod v2).
CC      ?= gcc
# libgpiod flags from pkg-config, or the Debian defaults without it.
CFLAGS  := -std=c17 -Wall -Wextra -Werror -O2 -g $(shell pkg-config --cflags libgpiod 2>/dev/null)
LDLIBS  := $(or $(shell pkg-config --libs libgpiod 2>/dev/null),-lgpiod)

TARGET  := sensortest

.PHONY: all asan test clean

all: $(TARGET)

$(TARGET): sensortest.c timing.c timing.h
	$(CC) $(CFLAGS) -o $@ sensortest.c timing.c $(LDLIBS)

# AddressSanitizer + UBSan build for leak/memory checks.
asan: sensortest.c timing.c timing.h
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
		-o $(TARGET)-asan sensortest.c timing.c $(LDLIBS)

# SYNTHETIC unit tests of the -t pairing rules, under ASan + UBSan.
test_timing: test_timing.c timing.c timing.h
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
		-o $@ test_timing.c timing.c

# Hardware smoke test on the Pi: line settings + clean ASan exit.
test: asan test_timing
	./test_timing
	sh ./smoketest.sh

clean:
	rm -f $(TARGET) $(TARGET)-asan test_timing
