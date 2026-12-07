# Sensor worker (Mechanism E). See DESIGN.md section 2.
#   make          build ./sensord (needs libgpiod v2) and ./sensord-recv
#   make test     SIMULATED tests: real worker process and socket, fake GPIO
#   make asan     the same tests with the worker and harness under ASan + UBSan
#   make hwtest   ACTUAL hardware smoke test on the Pi (no touching needed)
CC      ?= gcc
CFLAGS  := -std=c17 -Wall -Wextra -Werror -O2 -g -I../common -I../classifier -I../hub
ASAN    := -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
# libgpiod flags from pkg-config; without pkg-config (it is not always
# installed) fall back to the Debian defaults: headers in /usr/include and
# -lgpiod. Before, a missing pkg-config silently gave empty flags and the
# real worker failed to link.
GPIOD_CFLAGS ?= $(shell pkg-config --cflags libgpiod 2>/dev/null)
GPIOD_LIBS   ?= $(or $(shell pkg-config --libs libgpiod 2>/dev/null),-lgpiod)

WORKER_HDRS := line.h ../common/msg.h ../classifier/classifier.h
ORDER_SRCS  := ../hub/order.c ../classifier/classifier.c
HUB_HDRS    := testhub.h ../hub/order.h $(WORKER_HDRS)

.PHONY: all test asan hwtest clean

all: sensord sensord-recv

sensord: sensord.c line_gpiod.c $(WORKER_HDRS)
	$(CC) $(CFLAGS) $(GPIOD_CFLAGS) -o $@ sensord.c line_gpiod.c $(GPIOD_LIBS)

sensord-asan: sensord.c line_gpiod.c $(WORKER_HDRS)
	$(CC) $(CFLAGS) $(GPIOD_CFLAGS) $(ASAN) -o $@ sensord.c line_gpiod.c $(GPIOD_LIBS)

# SIMULATED worker for tests only: same sensord.c, fake line, no GPIO.
sensord-sim: sensord.c line_fake.c sensord_fake.h $(WORKER_HDRS)
	$(CC) $(CFLAGS) -o $@ sensord.c line_fake.c

sensord-sim-asan: sensord.c line_fake.c sensord_fake.h $(WORKER_HDRS)
	$(CC) $(CFLAGS) $(ASAN) -o $@ sensord.c line_fake.c

sensord-recv: recv.c testhub.c $(ORDER_SRCS) $(HUB_HDRS)
	$(CC) $(CFLAGS) -o $@ recv.c testhub.c $(ORDER_SRCS)

test_sensord: test_sensord.c testhub.c $(ORDER_SRCS) $(HUB_HDRS) sensord_fake.h
	$(CC) $(CFLAGS) -o $@ test_sensord.c testhub.c $(ORDER_SRCS)

test_sensord-asan: test_sensord.c testhub.c $(ORDER_SRCS) $(HUB_HDRS) sensord_fake.h
	$(CC) $(CFLAGS) $(ASAN) -o $@ test_sensord.c testhub.c $(ORDER_SRCS)

test: sensord-sim test_sensord
	./test_sensord ./sensord-sim

asan: sensord-sim-asan test_sensord-asan
	./test_sensord-asan ./sensord-sim-asan

hwtest: sensord-asan sensord-recv
	sh ./hwtest.sh

clean:
	rm -f sensord sensord-asan sensord-sim sensord-sim-asan sensord-recv \
		test_sensord test_sensord-asan
