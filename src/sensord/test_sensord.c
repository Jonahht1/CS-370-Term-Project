/*
 * test_sensord.c - automated tests of the real worker process over a real
 * socket, with SIMULATED sensor input.
 *
 * SIMULATED: the worker under test is `sensord-sim`, the same sensord.c
 * linked with line_fake.c instead of libgpiod. No GPIO is touched; every
 * edge is written by this harness through a pipe, stamped with this
 * process's CLOCK_MONOTONIC. What IS real: the worker process, its
 * startup and edge logic, its outbox, the SOCK_SEQPACKET socketpair on
 * fd 3, non-blocking sends, signals, and exit paths. Every message
 * received is also passed through the hub's ordering module
 * (src/hub/order.c), as the hub will, so contract violations are caught.
 * Hardware behaviour is tested separately (hwtest.sh, on the Pi).
 *
 *   test_sensord <path to sensord-sim>
 *
 * Exit status is 0 only if every check passes.
 */
#define _POSIX_C_SOURCE 200809L

#include "order.h"
#include "testhub.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MS(x) ((uint64_t)(x) * 1000000ull)

static int checks, failures;

#define CHECK(cond)                                                       \
	do {                                                              \
		checks++;                                                 \
		if (!(cond)) {                                            \
			failures++;                                       \
			fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__,   \
				__LINE__, #cond);                         \
		}                                                         \
	} while (0)

static const char *bin;
static struct th_worker w;
static struct ord o;
static enum cls_sensor cur;
static unsigned protocol_failures, timing_faults;
static uint32_t next_seq; /* seq expected on the next message */
static int seq_ok;

static void on_out(void *ctx, const struct ord_out *out)
{
	(void)ctx;
	if (out->type == ORD_OUT_WORKER_FAILED &&
	    out->u.failed.reason == ORD_R_PROTOCOL)
		protocol_failures++;
	if (out->type == ORD_OUT_TIMING_FAULT)
		timing_faults++;
}

static void msleep(int ms)
{
	struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

/* Start sensord-sim for sensor s with -P/-Q/-H and extra env. */
static void spawn(enum cls_sensor s, const char *p, const char *q,
		  const char *h, char *const env[], int sndbuf)
{
	struct cls_config ccfg;
	struct ord_config ocfg;
	char *args[] = { (char *)bin, "-P", (char *)p, "-Q", (char *)q,
			 "-H", (char *)h, (char *)th_sensor_name(s), "7",
			 NULL };

	cls_default_config(&ccfg);
	ord_default_config(&ocfg);
	ord_init(&o, &ccfg, &ocfg, on_out, NULL);
	protocol_failures = timing_faults = 0;
	next_seq = 0;
	seq_ok = 1;
	cur = s;
	CHECK(th_spawn(&w, bin, args, env, 1, sndbuf) == 0);
	ord_worker_started(&o, s, 7, w.t_fork);
}

/* Receive one message, check its seq, and pass it to the ordering module. */
static int get(int timeout_ms, struct dm_msg *m, uint64_t *rx)
{
	uint64_t r;
	int got = th_recv(&w, timeout_ms, m, &r);

	if (got == 1) {
		if (m->seq != next_seq)
			seq_ok = 0;
		next_seq = m->seq + 1;
		ord_message(&o, cur, m, r);
		if (rx)
			*rx = r;
	}
	return got;
}

/* Receive until a message of `type` (others are still checked). */
static int get_type(int timeout_ms, enum dm_type type, struct dm_msg *m,
		    uint64_t *rx)
{
	uint64_t deadline = th_now() + MS(timeout_ms);

	while (th_now() < deadline) {
		int left = (int)((deadline - th_now()) / 1000000ull) + 1;

		if (get(left, m, rx) != 1)
			return 0;
		if (m->type == type)
			return 1;
	}
	return 0;
}

/* Receive until a READING (skipping PROGRESS and ERROR). */
static int get_reading(int timeout_ms, struct dm_msg *m)
{
	return get_type(timeout_ms, DM_READING, m, NULL);
}

static int exit_status(int timeout_ms)
{
	int status;

	if (th_wait(&w, timeout_ms, &status) < 0)
		return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* SIGTERM, then expect BYE, end of stream, and exit status 0. */
static void stop_cleanly(void)
{
	struct dm_msg m;

	kill(w.pid, SIGTERM);
	CHECK(get_type(2000, DM_BYE, &m, NULL));
	CHECK(get(1000, &m, NULL) == -1); /* nothing after BYE */
	CHECK(exit_status(2000) == 0);
}

static void startup_pair(enum cls_sensor s, struct dm_msg *init,
			 uint64_t *init_rx)
{
	struct dm_msg m;

	CHECK(get(2000, &m, NULL) == 1 && m.type == DM_HELLO);
	CHECK(m.seq == 0 && m.gen == 7 && m.sensor == s && m.safe_ns == 0);
	CHECK(m.pid == (uint32_t)w.pid);
	CHECK(get(2000, init, init_rx) == 1 && init->type == DM_READING &&
	      init->kind == DM_INITIAL);
	CHECK(init->seq == 1 && init->safe_ns == 0);
	CHECK(init->t_event_ns > w.t_fork && init->t_event_ns <= *init_rx);
}

/* ---- tests ---- */

/* HELLO, INITIAL, then PROGRESS every P while the sensor is quiet. */
static void test_startup_and_quiet_progress(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	struct dm_msg init, m;
	uint64_t rx, init_rx, prev_rx = 0, first_safe = 0, last_safe = 0;
	uint64_t max_gap = 0, end;
	unsigned n = 0;
	int monotonic = 1;

	spawn(CLS_BEAM_LO, "100", "5", "5000", env, 0);
	startup_pair(CLS_BEAM_LO, &init, &init_rx);
	CHECK(init.state == CLS_INACTIVE); /* beam HIGH = clear */
	end = th_now() + MS(700);
	while (th_now() < end && get(300, &m, &rx) == 1) {
		CHECK(m.type == DM_PROGRESS);
		CHECK(m.safe_ns <= rx);
		/* Promise trails the receive time by about Q, not by P. */
		CHECK(rx - m.safe_ns < MS(5) + MS(45));
		if (n == 0) {
			first_safe = m.safe_ns;
		} else {
			if (rx - prev_rx > max_gap)
				max_gap = rx - prev_rx;
			if (m.safe_ns < last_safe)
				monotonic = 0;
		}
		last_safe = m.safe_ns;
		prev_rx = rx;
		n++;
	}
	CHECK(n >= 5);
	CHECK(max_gap <= MS(250)); /* P = 100 ms, generous slack */
	CHECK(monotonic);
	CHECK(last_safe >= first_safe + MS(300)); /* promises advance */
	CHECK(first_safe > init.t_event_ns);
	stop_cleanly();
	CHECK(seq_ok);
	CHECK(protocol_failures == 0 && timing_faults == 0);
	th_cleanup(&w);
}

/* Door settings and mapping: HIGH = open, LOW = closed. */
static void test_door_mapping(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	struct dm_msg m, init;
	uint64_t init_rx, ts;

	spawn(CLS_DOOR, "100", "5", "5000", env, 0);
	CHECK(get(2000, &m, NULL) == 1 && m.type == DM_HELLO &&
	      m.gpio == 27 && m.debounce_us == 50000);
	CHECK(get(2000, &init, &init_rx) == 1 && init.kind == DM_INITIAL &&
	      init.state == CLS_ACTIVE); /* open */
	ts = th_now();
	th_inject(&w, ts, 0, 0); /* falling: closed */
	CHECK(get_reading(1000, &m) && m.kind == DM_EDGE &&
	      m.state == CLS_INACTIVE && m.t_event_ns == ts);
	stop_cleanly();
	CHECK(protocol_failures == 0);
	th_cleanup(&w);
}

/*
 * Edges keep their exact timestamps and line seqnos, and a PROGRESS
 * follows each batch at once (P is 1 s here, so it cannot be the timer).
 */
static void test_edges_and_activity_progress(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	struct dm_msg m, init;
	uint64_t rx, init_rx, ts1, ts2;

	spawn(CLS_BEAM_HI, "1000", "5", "5000", env, 0);
	startup_pair(CLS_BEAM_HI, &init, &init_rx);
	CHECK(get_type(2000, DM_PROGRESS, &m, NULL)); /* first one */

	ts1 = th_now();
	th_inject(&w, ts1, 0, 0);
	CHECK(get(500, &m, NULL) == 1 && m.type == DM_READING &&
	      m.kind == DM_EDGE && m.state == CLS_ACTIVE &&
	      m.t_event_ns == ts1 && m.line_seqno == 1);
	CHECK(get(500, &m, &rx) == 1 && m.type == DM_PROGRESS);
	CHECK(rx - ts1 < MS(300) && m.safe_ns > ts1);

	msleep(20);
	ts2 = th_now();
	th_inject(&w, ts2, 1, 0);
	CHECK(get(500, &m, NULL) == 1 && m.kind == DM_EDGE &&
	      m.state == CLS_INACTIVE && m.t_event_ns == ts2 &&
	      m.line_seqno == 2);
	CHECK(get(500, &m, NULL) == 1 && m.type == DM_PROGRESS &&
	      m.safe_ns > ts2 && m.edges == 2 && m.readings == 3 &&
	      m.lost == 0 && m.resyncs == 0);
	CHECK(o.n.applied >= 3); /* INITIAL + 2 edges ordered and fed */
	stop_cleanly();
	CHECK(seq_ok);
	CHECK(protocol_failures == 0 && timing_faults == 0);
	th_cleanup(&w);
}

/* A sensor changing every 10 ms still gets progress at least every P. */
static void test_progress_during_continuous_activity(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	enum { N = 60 };
	uint64_t ts[N], rx, prev_prog = 0, max_gap = 0, last_safe = 0, end;
	struct dm_msg m, init;
	uint64_t init_rx;
	unsigned got = 0, progress = 0;
	int exact = 1;

	spawn(CLS_BEAM_LO, "100", "5", "5000", env, 0);
	startup_pair(CLS_BEAM_LO, &init, &init_rx);
	for (int i = 0; i < N; i++) {
		ts[i] = th_now();
		th_inject(&w, ts[i], i % 2, 0); /* falling, rising, ... */
		end = th_now() + MS(10);
		while (th_now() < end) {
			int left = (int)((end - th_now()) / 1000000ull) + 1;

			if (get(left, &m, &rx) != 1)
				continue;
			if (m.type == DM_READING) {
				if (got >= N || m.t_event_ns != ts[got])
					exact = 0;
				got++;
			} else if (m.type == DM_PROGRESS) {
				if (prev_prog && rx - prev_prog > max_gap)
					max_gap = rx - prev_prog;
				prev_prog = rx;
				last_safe = m.safe_ns;
				progress++;
			}
		}
	}
	end = th_now() + MS(300);
	while (th_now() < end && get(100, &m, &rx) == 1) {
		if (m.type == DM_READING) {
			if (got >= N || m.t_event_ns != ts[got])
				exact = 0;
			got++;
		} else if (m.type == DM_PROGRESS) {
			last_safe = m.safe_ns;
			progress++;
		}
	}
	CHECK(got == N && exact);
	CHECK(progress >= 6);
	CHECK(max_gap <= MS(250));
	CHECK(last_safe > ts[N - 1]);
	stop_cleanly();
	CHECK(seq_ok);
	CHECK(protocol_failures == 0 && timing_faults == 0);
	th_cleanup(&w);
}

/*
 * Lost edges: a seqno gap, and an edge repeating the current direction.
 * Each gives RESYNC unknown at the last good edge time L (not a made-up
 * time), a non-fatal ERROR, then the new edge's state at its own time.
 */
static void test_lost_events_resync(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	struct dm_msg m, init;
	uint64_t init_rx, ts1, ts2, ts3;

	spawn(CLS_BEAM_LO, "1000", "5", "5000", env, 0);
	startup_pair(CLS_BEAM_LO, &init, &init_rx);

	ts1 = th_now();
	th_inject(&w, ts1, 0, 0); /* seqno 1: blocked */
	CHECK(get_reading(500, &m) && m.state == CLS_ACTIVE &&
	      m.t_event_ns == ts1);

	msleep(5);
	ts2 = th_now();
	th_inject(&w, ts2, 1, 5); /* seqnos 2-4 lost */
	CHECK(get_reading(500, &m) && m.kind == DM_RESYNC &&
	      m.state == CLS_UNKNOWN && m.t_event_ns == ts1);
	CHECK(get(500, &m, NULL) == 1 && m.type == DM_ERROR &&
	      m.kind == DM_ERR_EVENTS_LOST && !m.fatal);
	CHECK(get(500, &m, NULL) == 1 && m.type == DM_READING &&
	      m.kind == DM_EDGE && m.state == CLS_INACTIVE &&
	      m.t_event_ns == ts2);

	msleep(5);
	ts3 = th_now();
	th_inject(&w, ts3, 1, 0); /* seqno 6, rising again: repeat */
	CHECK(get_reading(500, &m) && m.kind == DM_RESYNC &&
	      m.state == CLS_UNKNOWN && m.t_event_ns == ts2);
	CHECK(get_reading(500, &m) && m.kind == DM_EDGE &&
	      m.state == CLS_INACTIVE && m.t_event_ns == ts3);
	CHECK(get_type(500, DM_PROGRESS, &m, NULL) && m.lost == 4 &&
	      m.resyncs == 2);
	stop_cleanly();
	CHECK(seq_ok);
	CHECK(protocol_failures == 0); /* RESYNC at L may be a timing fault */
	th_cleanup(&w);
}

/* Read-window startup: one flicker retries; three give INITIAL unknown. */
static void test_startup_read_window(void)
{
	char *env1[] = { "SENSORD_FAKE_LEVEL=0", "SENSORD_FAKE_DISTURB=1",
			 NULL };
	char *env3[] = { "SENSORD_FAKE_LEVEL=0", "SENSORD_FAKE_DISTURB=3",
			 NULL };
	struct dm_msg m, init;
	uint64_t init_rx, ts;

	spawn(CLS_BEAM_LO, "100", "5", "5000", env1, 0);
	startup_pair(CLS_BEAM_LO, &init, &init_rx);
	CHECK(init.state == CLS_ACTIVE); /* known on the 2nd try */
	CHECK(get(500, &m, NULL) == 1 && m.type == DM_PROGRESS &&
	      m.edges == 2 && m.readings == 1); /* flicker not reported */
	stop_cleanly();
	CHECK(protocol_failures == 0);
	th_cleanup(&w);

	spawn(CLS_BEAM_LO, "100", "5", "5000", env3, 0);
	startup_pair(CLS_BEAM_LO, &init, &init_rx);
	CHECK(init.state == CLS_UNKNOWN); /* never invented */
	CHECK(get(500, &m, NULL) == 1 && m.type == DM_ERROR &&
	      m.kind == DM_ERR_STARTUP_UNSTABLE && !m.fatal);
	ts = th_now();
	th_inject(&w, ts, 0, 0); /* the next edge establishes the state */
	CHECK(get_reading(500, &m) && m.kind == DM_EDGE &&
	      m.state == CLS_ACTIVE && m.t_event_ns == ts);
	CHECK(get_type(500, DM_PROGRESS, &m, NULL) && m.resyncs == 0 &&
	      m.lost == 0);
	stop_cleanly();
	CHECK(protocol_failures == 0);
	th_cleanup(&w);
}

/* Hub closes its end: the worker exits promptly (status 3). */
static void test_hub_disconnect(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	struct dm_msg init;
	uint64_t init_rx, t0;
	int st;

	/* P = 5 s: no send is due, so only the hang-up can end it fast. */
	spawn(CLS_BEAM_LO, "5000", "5", "5000", env, 0);
	startup_pair(CLS_BEAM_LO, &init, &init_rx);
	CHECK(get_type(1000, DM_PROGRESS, &init, NULL)); /* outbox empty */
	t0 = th_now();
	th_close_sock(&w);
	st = exit_status(2000);
	CHECK(st == 3);
	CHECK(th_now() - t0 < MS(1000));
	th_cleanup(&w);
}

/*
 * Hub alive but not reading: sends would block. The worker never blocks
 * and exits (status 3) once nothing could be sent for H = 500 ms.
 */
static void test_hub_stuck(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	uint64_t t0;
	int st;

	spawn(CLS_BEAM_LO, "20", "5", "500", env, 1);
	t0 = th_now();
	for (int i = 0; i < 300; i++)
		th_inject(&w, th_now(), i % 2 == 0 ? 0 : 1, 0);
	st = exit_status(5000);
	CHECK(st == 3);
	CHECK(th_now() - t0 >= MS(500));
	th_cleanup(&w);
}

/*
 * Hub slow for a while, then reading again: the outbox fills, the worker
 * stops reading edges instead of dropping them, and every edge arrives
 * exactly once, in order, with its original timestamp. The ordering
 * module sees no timing fault, so no PROGRESS promise overtook a reading.
 */
static void test_slow_hub_no_loss(void)
{
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	enum { N = 150 };
	uint64_t ts[N], end;
	struct dm_msg m, init;
	uint64_t init_rx;
	unsigned got = 0, resync = 0;
	int exact = 1, unread = 0;

	spawn(CLS_BEAM_HI, "20", "5", "5000", env, 1);
	startup_pair(CLS_BEAM_HI, &init, &init_rx);
	for (int i = 0; i < N; i++) {
		struct timespec tick = { 0, 2000000 }; /* 2 ms */

		ts[i] = th_now();
		th_inject(&w, ts[i], i % 2, 0);
		nanosleep(&tick, NULL);
	}
	msleep(200);
	/* Backpressure, not loss: edges are still waiting in the pipe. */
	CHECK(ioctl(w.evfd, FIONREAD, &unread) == 0 && unread > 0);
	end = th_now() + MS(3000);
	while (got < N && th_now() < end && get(300, &m, NULL) == 1) {
		if (m.type != DM_READING)
			continue;
		if (m.kind == DM_RESYNC)
			resync++;
		else if (got >= N || m.t_event_ns != ts[got++])
			exact = 0;
	}
	CHECK(got == N && exact);
	CHECK(resync == 0);
	CHECK(seq_ok);
	CHECK(protocol_failures == 0 && timing_faults == 0);
	stop_cleanly();
	th_cleanup(&w);
}

/* GPIO request failure and a read failure: fatal ERROR, exit 1. */
static void test_fatal_errors(void)
{
	char *env_fail[] = { "SENSORD_FAKE_FAIL=open", NULL };
	char *env[] = { "SENSORD_FAKE_LEVEL=1", NULL };
	struct dm_msg m, init;
	uint64_t init_rx;
	unsigned readings = 0;

	spawn(CLS_DOOR, "100", "5", "5000", env_fail, 0);
	CHECK(get(2000, &m, NULL) == 1 && m.type == DM_HELLO);
	CHECK(get(2000, &m, NULL) == 1 && m.type == DM_ERROR &&
	      m.kind == DM_ERR_GPIO_REQUEST && m.fatal);
	while (get(1000, &m, NULL) == 1)
		readings += m.type == DM_READING;
	CHECK(readings == 0);
	CHECK(exit_status(2000) == 1);
	th_cleanup(&w);

	spawn(CLS_BEAM_LO, "100", "5", "5000", env, 0);
	startup_pair(CLS_BEAM_LO, &init, &init_rx);
	close(w.evfd); /* simulated read failure */
	w.evfd = -1;
	CHECK(get_type(2000, DM_ERROR, &m, NULL) &&
	      m.kind == DM_ERR_GPIO_READ && m.fatal);
	CHECK(exit_status(2000) == 1);
	CHECK(protocol_failures == 0);
	th_cleanup(&w);
}

/* Bad arguments or no hub socket on fd 3: exit 2, nothing sent. */
static void test_usage_errors(void)
{
	char cmd[512];
	struct dm_msg m;
	int st;

	{
		char *args[] = { (char *)bin, "beam_mid", "1", NULL };

		CHECK(th_spawn(&w, bin, args, NULL, 1, 0) == 0);
		CHECK(get(1000, &m, NULL) == -1);
		CHECK(exit_status(2000) == 2);
		th_cleanup(&w);
	}
	{
		char *args[] = { (char *)bin, "door", "0", NULL };

		CHECK(th_spawn(&w, bin, args, NULL, 1, 0) == 0);
		CHECK(get(1000, &m, NULL) == -1);
		CHECK(exit_status(2000) == 2);
		th_cleanup(&w);
	}
	snprintf(cmd, sizeof(cmd), "%s beam_lo 1 3</dev/null 2>/dev/null",
		 bin);
	st = system(cmd);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 2);
}

struct test {
	const char *name;
	void (*fn)(void);
};

static const struct test tests[] = {
	{ "startup, then progress while quiet", test_startup_and_quiet_progress },
	{ "door settings and state mapping", test_door_mapping },
	{ "edges keep timestamps; progress per batch", test_edges_and_activity_progress },
	{ "progress during continuous activity", test_progress_during_continuous_activity },
	{ "lost events give RESYNC at last good edge", test_lost_events_resync },
	{ "startup read window and unknown INITIAL", test_startup_read_window },
	{ "hub disconnect: prompt exit", test_hub_disconnect },
	{ "hub stuck: bounded wait, exit", test_hub_stuck },
	{ "slow hub: bounded outbox, nothing lost", test_slow_hub_no_loss },
	{ "fatal GPIO errors", test_fatal_errors },
	{ "usage and setup errors", test_usage_errors },
};

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s <path to sensord-sim>\n", argv[0]);
		return 2;
	}
	bin = argv[1];
	signal(SIGPIPE, SIG_IGN);
	for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int before = failures;

		tests[i].fn();
		printf("%s  SIMULATED  %s\n",
		       failures == before ? "ok  " : "FAIL", tests[i].name);
		fflush(stdout);
	}
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
