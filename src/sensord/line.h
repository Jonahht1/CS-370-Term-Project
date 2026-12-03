/*
 * line.h - the one GPIO input line a sensor worker watches.
 *
 * Two implementations, chosen at link time:
 *   line_gpiod.c  the real one (libgpiod v2), linked into `sensord`.
 *   line_fake.c   SIMULATED, linked only into the test build
 *                 `sensord-sim`: events come from a pipe written by the
 *                 test harness. It never touches real GPIO.
 */
#ifndef LINE_H
#define LINE_H

#include <stdint.h>

/* Settings for one sensor (the same values sensortest uses). */
struct sensor_def {
	const char *name;          /* beam_lo, beam_hi, door */
	unsigned int gpio;         /* BCM number == line offset on gpiochip0 */
	int pull_up;               /* 1: internal pull-up, 0: bias disabled */
	unsigned long debounce_us; /* kernel debounce, 0 = none */
	int high_is_active;        /* 1 if HIGH means blocked/open */
};

struct line_event {
	uint64_t ts_ns;   /* kernel CLOCK_MONOTONIC edge timestamp */
	uint64_t seqno;   /* kernel per-line sequence number */
	int rising;       /* 1 rising (now HIGH), 0 falling (now LOW) */
};

struct line;

/*
 * Request the line as an input with both-edge detection and monotonic
 * timestamps. Returns NULL on failure, with *code set to DM_ERR_GPIO_OPEN
 * or DM_ERR_GPIO_REQUEST.
 */
struct line *line_open(const struct sensor_def *s, const char *consumer,
		       int *code);

/* File descriptor that poll() reports readable when events are queued. */
int line_fd(const struct line *l);

/* Current level: 1 HIGH, 0 LOW, -1 error. */
int line_get_value(struct line *l);

/*
 * Read up to max queued events without blocking. Returns the number read
 * (0 if none are queued) or -1 on error.
 */
int line_read_events(struct line *l, struct line_event *ev, int max);

void line_close(struct line *l);

#endif /* LINE_H */
