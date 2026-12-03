/*
 * sensord_fake.h - record format the test harness writes to the
 * SIMULATED line (line_fake.c). Test build only.
 */
#ifndef SENSORD_FAKE_H
#define SENSORD_FAKE_H

#include <stdint.h>

struct fake_event {
	uint64_t ts_ns;  /* CLOCK_MONOTONIC */
	uint32_t seqno;  /* 0 = next in sequence */
	uint8_t rising;
	uint8_t pad[3];
};

_Static_assert(sizeof(struct fake_event) == 16, "fake_event size");

#endif /* SENSORD_FAKE_H */
