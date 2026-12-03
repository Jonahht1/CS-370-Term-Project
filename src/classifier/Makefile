# Doorway activity classifier: pure C, no libgpiod, builds anywhere.
CC      ?= gcc
CFLAGS  := -std=c17 -Wall -Wextra -Werror -O2 -g

SRCS    := classifier.c test_classifier.c
HDRS    := classifier.h

.PHONY: all test asan clean

all: test_classifier

test_classifier: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

# AddressSanitizer + UBSan build of the tests.
test_classifier-asan: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -O1 -fsanitize=address,undefined \
		-fno-sanitize-recover=all -fno-omit-frame-pointer -o $@ $(SRCS)

test: test_classifier
	./test_classifier

asan: test_classifier-asan
	./test_classifier-asan

clean:
	rm -f test_classifier test_classifier-asan
