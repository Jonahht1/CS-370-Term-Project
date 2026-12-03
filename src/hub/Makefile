# Hub (Mechanism E): the pure-C ordering module and the hub process.
# Reuses the classifier from ../classifier and the message contract in ../common.
#   make          build ./hub (and the ordering tests)
#   make test     ordering tests (SYNTHETIC) + hub tests with SIMULATED workers
#   make asan     the same under ASan + UBSan (hub and workers)
CC      ?= gcc
CFLAGS  := -std=c17 -Wall -Wextra -Werror -O2 -g -I../classifier -I../common

SRCS    := order.c ../classifier/classifier.c test_order.c
HDRS    := order.h ../classifier/classifier.h ../common/msg.h

.PHONY: all test asan clean sim

HUB_SRCS := hub.c order.c ../classifier/classifier.c

all: hub test_order

hub: $(HUB_SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(HUB_SRCS)

hub-asan: $(HUB_SRCS) $(HDRS)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined \
		-fno-sanitize-recover=all -fno-omit-frame-pointer -o $@ $(HUB_SRCS)

test_hub: test_hub.c ../sensord/sensord_fake.h
	$(CC) $(CFLAGS) -o $@ test_hub.c

# SIMULATED workers come from ../sensord (fake GPIO; no libgpiod needed).
sim:
	$(MAKE) -C ../sensord sensord-sim sensord-sim-asan

test_order: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

# AddressSanitizer + UBSan build of the tests.
test_order-asan: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined \
		-fno-sanitize-recover=all -fno-omit-frame-pointer -o $@ $(SRCS)

test: test_order hub test_hub sim
	./test_order
	./test_hub ./hub ../sensord/sensord-sim

asan: test_order-asan hub-asan test_hub sim
	./test_order-asan
	./test_hub ./hub-asan ../sensord/sensord-sim-asan

clean:
	rm -f test_order test_order-asan hub hub-asan test_hub
