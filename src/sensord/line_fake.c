/*
 * line_fake.c - SIMULATED line.h implementation for the test build only.
 *
 * Linked into `sensord-sim`, never into `sensord`. It touches no GPIO.
 * The test harness drives it:
 *   fd 4 (or $SENSORD_FAKE_FD), or the FIFO $SENSORD_FAKE_DIR/<sensor>.fifo
 *       when that is set (so a test can feed workers the hub starts):
 *       read end of a pipe. The harness writes
 *       struct fake_event records (sensord_fake.h). A record with seqno 0
 *       gets the next sequence number; any other seqno is used as given,
 *       so the harness can simulate lost events. Pipe EOF or error is a
 *       read error, like a failed GPIO read.
 *   $SENSORD_FAKE_LEVEL    initial level, 0 or 1 (default 1).
 *   $SENSORD_FAKE_DISTURB  number of level reads, from the first, during
 *       which the line "flickers": two edges stamped during the read,
 *       which leave the level unchanged (default 0).
 *   $SENSORD_FAKE_FAIL=open  line_open fails as if the line were busy.
 * Timestamps come from the harness's own CLOCK_MONOTONIC reads, the same
 * clock the worker uses.
 */
#define _POSIX_C_SOURCE 200809L

#include "line.h"
#include "msg.h"
#include "sensord_fake.h"

#include <errno.h>
#include <stdio.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FAKE_PENDING 4

struct line {
	int fd;
	int level;
	int disturb;          /* reads left that flicker */
	uint64_t next_seqno;
	struct line_event pending[FAKE_PENDING]; /* flicker edges */
	int npending;
};

static uint64_t mono_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int env_int(const char *name, int def)
{
	const char *v = getenv(name);

	return v && *v ? atoi(v) : def;
}

struct line *line_open(const struct sensor_def *s, const char *consumer,
		       int *code)
{
	const char *fail = getenv("SENSORD_FAKE_FAIL");
	struct line *l;
	int flags;

	(void)consumer;
	*code = DM_ERR_GPIO_REQUEST;
	if (fail && strcmp(fail, "open") == 0)
		return NULL;
	l = calloc(1, sizeof(*l));
	if (!l)
		return NULL;
	if (getenv("SENSORD_FAKE_DIR")) {
		char path[256];

		snprintf(path, sizeof(path), "%s/%s.fifo",
			 getenv("SENSORD_FAKE_DIR"), s->name);
		l->fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	} else {
		l->fd = env_int("SENSORD_FAKE_FD", 4);
	}
	l->level = env_int("SENSORD_FAKE_LEVEL", 1) != 0;
	l->disturb = env_int("SENSORD_FAKE_DISTURB", 0);
	l->next_seqno = 1;
	flags = fcntl(l->fd, F_GETFL);
	if (flags < 0 || fcntl(l->fd, F_SETFL, flags | O_NONBLOCK) < 0) {
		free(l);
		return NULL;
	}
	return l;
}

int line_fd(const struct line *l)
{
	return l->fd;
}

static void add_pending(struct line *l, int rising)
{
	struct line_event *e = &l->pending[l->npending++];

	e->ts_ns = mono_now();
	e->seqno = l->next_seqno++;
	e->rising = rising;
}

int line_get_value(struct line *l)
{
	if (l->disturb > 0 && l->npending + 2 <= FAKE_PENDING) {
		l->disturb--;
		add_pending(l, !l->level); /* flicker away ... */
		add_pending(l, l->level);  /* ... and back */
	}
	return l->level;
}

int line_read_events(struct line *l, struct line_event *ev, int max)
{
	int n = 0;

	while (n < max && l->npending > 0) {
		ev[n++] = l->pending[0];
		memmove(&l->pending[0], &l->pending[1],
			(size_t)(--l->npending) * sizeof(l->pending[0]));
	}
	while (n < max) {
		struct fake_event fe;
		ssize_t r = read(l->fd, &fe, sizeof(fe));

		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 && errno == EAGAIN)
			break;
		if (r != (ssize_t)sizeof(fe))
			return n > 0 ? n : -1; /* EOF or error */
		ev[n].ts_ns = fe.ts_ns;
		ev[n].seqno = fe.seqno ? fe.seqno : l->next_seqno;
		ev[n].rising = fe.rising != 0;
		l->next_seqno = ev[n].seqno + 1;
		l->level = ev[n].rising;
		n++;
	}
	return n;
}

void line_close(struct line *l)
{
	if (l && getenv("SENSORD_FAKE_DIR"))
		close(l->fd);
	free(l);
}
