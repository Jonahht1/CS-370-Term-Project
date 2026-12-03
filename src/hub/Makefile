# Hub event-ordering module (Mechanism E): pure C, no libgpiod, builds anywhere.
# Reuses the classifier from ../classifier and the message contract in ../common.
CC      ?= gcc
CFLAGS  := -std=c17 -Wall -Wextra -Werror -O2 -g -I../classifier -I../common

SRCS    := order.c ../classifier/classifier.c test_order.c
HDRS    := order.h ../classifier/classifier.h ../common/msg.h

.PHONY: all test asan clean

all: test_order

test_order: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

# AddressSanitizer + UBSan build of the tests.
test_order-asan: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined \
		-fno-sanitize-recover=all -fno-omit-frame-pointer -o $@ $(SRCS)

test: test_order
	./test_order

asan: test_order-asan
	./test_order-asan

clean:
	rm -f test_order test_order-asan
