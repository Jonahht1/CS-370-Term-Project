/*
 * testhub.h - a minimal stand-in for the hub's side of one worker, used
 * by the worker tests and by sensord-recv. It is NOT the hub: no
 * supervision, restart, or logging. It starts a worker the way the hub
 * will (socketpair on fd 3, every other descriptor close-on-exec),
 * receives its messages, and can feed SIMULATED edges to a sensord-sim
 * worker through a pipe on fd 4.
 */
#ifndef TESTHUB_H
#define TESTHUB_H

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#include "msg.h"

struct th_worker {
	pid_t pid;
	int sock;        /* hub end of the socketpair, or -1 once closed */
	int evfd;        /* write end of the fake-event pipe, or -1 */
	uint64_t t_fork; /* CLOCK_MONOTONIC read just before fork */
};

uint64_t th_now(void);

/*
 * Start `bin` with argv `args` (args[0] is the program name; NULL-ended).
 * env: NULL-ended "NAME=value" strings to set in the child, or NULL.
 * fake: also give it a fake-event pipe on fd 4. sndbuf > 0: shrink the
 * worker's socket send buffer to make it fill quickly. Returns 0 or -1.
 */
int th_spawn(struct th_worker *w, const char *bin, char *const args[],
	     char *const env[], int fake, int sndbuf);

/* 1 message received, 0 timeout, -1 end of file or error. */
int th_recv(struct th_worker *w, int timeout_ms, struct dm_msg *m,
	    uint64_t *rx_ns);

/* SIMULATED edge for sensord-sim; seqno 0 = next in sequence. */
int th_inject(struct th_worker *w, uint64_t ts_ns, int rising,
	      uint32_t seqno);

/* Wait for the worker to exit. 0 and *status (waitpid style), or -1. */
int th_wait(struct th_worker *w, int timeout_ms, int *status);

/* Close the hub end of the socket (simulates the hub going away). */
void th_close_sock(struct th_worker *w);

/* Kill (if still running), reap, and close everything. */
void th_cleanup(struct th_worker *w);

/* One readable line describing a message, e.g. for sensord-recv. */
void th_format(const struct dm_msg *m, uint64_t rx_ns, char *buf,
	       size_t size);

const char *th_sensor_name(unsigned sensor);

#endif /* TESTHUB_H */
