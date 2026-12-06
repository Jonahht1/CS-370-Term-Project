/*
 * timing.h - decide which readings noticed which pin changes (sensortest -t).
 *
 * Pure C: no GPIO, clock, or file calls, so test_timing.c can check it.
 * Every time is CLOCK_MONOTONIC nanoseconds.
 */
#ifndef TIMING_H
#define TIMING_H

#include <stddef.h>
#include <stdint.h>

enum t_status {
	T_OK,         /* noticed; latency is noticed_ns - ref_ns */
	T_MISSED,     /* polling never saw it: it reverted between two checks */
	T_AMBIGUOUS,  /* cannot tell which reading goes with it; not counted */
	T_BOUNDARY,   /* before the first check or after the last; not counted */
	T_NUM_STATUS
};

/* One pin change recorded by Linux. */
struct t_event {
	uint64_t ref_ns;      /* when Linux recorded it */
	uint64_t noticed_ns;  /* when the program noticed it (0 = it did not) */
	unsigned long seq;    /* Linux's count of changes on this line, from 1 */
	int rising;
	enum t_status status;
};

/* One polling check; the pin was read between start_ns and end_ns. */
struct t_sample {
	uint64_t start_ns;
	uint64_t end_ns;
	int high;
};

struct t_summary {
	size_t count[T_NUM_STATUS];
	size_t lost;           /* gaps in seq: records Linux dropped */
	size_t unreferenced;   /* polled changes with no record before them */
	double mean_ns;        /* these four cover T_OK only; 0 if none */
	double median_ns;
	uint64_t p95_ns;       /* nearest rank */
	uint64_t max_ns;
};

/* Edge mode: set each status; noticed_ns must already be filled in. */
void t_classify_edges(struct t_event *ev, size_t n);

/*
 * Polling mode: set each status and noticed_ns. samples must hold every
 * check in order. Returns the number of unreferenced changes.
 */
size_t t_classify_polled(struct t_event *ev, size_t n,
			 const struct t_sample *s, size_t ns);

/* Count and summarize. scratch must have room for n values. */
struct t_summary t_summarize(const struct t_event *ev, size_t n,
			     uint64_t *scratch);

const char *t_status_name(enum t_status st);

#endif
