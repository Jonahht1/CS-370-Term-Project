/*
 * sensord.c - one sensor worker (Mechanism E). Selected design, see
 * DESIGN.md section 2; the message format is src/common/msg.h.
 *
 *   sensord [-P ms] [-Q ms] [-H ms] <beam_lo|beam_hi|door> <gen>
 *
 * The hub starts one copy per sensor with its end of a SOCK_SEQPACKET
 * socketpair on fd 3. The worker requests only its own GPIO line (same
 * bias and debounce as tools/sensortest), then sends:
 *   HELLO     first: pid, GPIO, debounce.
 *   INITIAL   the level read in a clean read window (or unknown).
 *   EDGE      each state change, with the kernel's original timestamp.
 *   RESYNC    unknown at the last good edge time when edges were lost.
 *   PROGRESS  a new safe_ns promise plus health counters: after every
 *             batch that produced readings, and at least every P.
 *   ERROR     problems; fatal ones are followed by exit.
 *   BYE       orderly exit after SIGTERM or SIGINT.
 * It writes nothing to disk and never invents a known state: when it
 * cannot tell the level, it reports unknown.
 *
 * safe_ns (exclusive promise: every reading with t_event < safe_ns has
 * been queued for sending before this message) comes from two bounds:
 *   - after the line's event queue is seen empty at T_check:
 *     T_check - Q. ASSUMPTION: the kernel makes an edge readable within
 *     Q of its timestamp (default 10 ms, not verified on the Pi 5).
 *   - after reading edges: last edge time + 1, because one line's events
 *     are queued in time order. This lets progress advance while the
 *     sensor is changing continuously.
 * Either assumption failing shows up at the hub as a timing fault, since
 * timestamps are never changed here.
 *
 * Sending never blocks: messages wait in a 64-entry outbox and go out
 * with MSG_DONTWAIT. While the outbox is too full for another batch the
 * worker stops reading edges (the kernel keeps queueing; an overflow
 * there shows up as a seqno gap). An unsent PROGRESS at the tail of the
 * outbox is updated in place instead of adding another; one with
 * readings behind it is left alone, since a newer promise must not
 * overtake them.
 *
 * Exit status: 0 orderly (BYE sent), 1 sensor error (fatal ERROR sent),
 * 2 usage or setup error, 3 hub gone (socket closed) or stuck (nothing
 * could be sent for H ms).
 */
#define _POSIX_C_SOURCE 200809L

#include "classifier.h" /* enum cls_sensor / cls_state numbering */
#include "line.h"
#include "msg.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define SOCK_FD 3
#define OUTBOX_CAP 64
#define EVENT_BATCH 16      /* edges read per wakeup, at most */
#define SLOTS_PER_EDGE 3    /* RESYNC + ERROR + EDGE in the worst case */
#define SLOTS_RESERVED 3    /* PROGRESS, ERROR, BYE */
#define STARTUP_TRIES 3
#define STARTUP_KEEP 16     /* edges after T2 kept from the read window */
#define STARTUP_DRAIN_MAX 8 /* batches drained per window, at most */
#define EXIT_FLUSH_NS 1000000000ull /* max wait to send BYE / ERROR */

enum { EXIT_OK = 0, EXIT_SENSOR = 1, EXIT_USAGE = 2, EXIT_HUB = 3 };

/*
 * Indexed by enum cls_sensor. Same values as the table in
 * tools/sensortest/sensortest.c (which stays unchanged): beams have an
 * external divider, so no internal bias and no debounce; the reed switch
 * needs the pull-up and 50 ms debounce. Beams: HIGH = clear. Door: HIGH =
 * open.
 */
static const struct sensor_def sensors[CLS_NUM_SENSORS] = {
	/* name      GPIO pull-up debounce high_is_active */
	{ "beam_lo", 17u, 0,      0,       0 },
	{ "beam_hi", 22u, 0,      0,       0 },
	{ "door",    27u, 1,      50000,   1 },
};

static volatile sig_atomic_t stop_requested;

static struct worker {
	const struct sensor_def *def;
	enum cls_sensor sensor;
	uint32_t gen;
	uint64_t progress_ns, margin_ns, hub_timeout_ns; /* P, Q, H */
	struct line *line;

	struct dm_msg box[OUTBOX_CAP]; /* ring: head, count */
	unsigned head, count;
	uint32_t seq;
	int blocked;             /* last send would have blocked */
	uint64_t blocked_since;

	uint64_t safe;           /* current promise */
	enum cls_state state;    /* last state reported */
	uint64_t last_good_ns;   /* L: last edge (or INITIAL) time reported */
	int have_seqno;
	uint64_t last_seqno;
	int have_edge_ns;
	uint64_t max_edge_ns;    /* latest edge timestamp read */
	uint32_t edges, readings, lost, resyncs;
} w;

static void on_signal(int signo)
{
	(void)signo;
	stop_requested = 1;
}

static uint64_t mono_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static enum cls_state state_for_level(int high)
{
	return high == w.def->high_is_active ? CLS_ACTIVE : CLS_INACTIVE;
}

/* ---- outbox ---- */

static unsigned outbox_free(void)
{
	return OUTBOX_CAP - w.count;
}

/* Append a message with the next seq and the current promise, or NULL. */
static struct dm_msg *push(enum dm_type type)
{
	struct dm_msg *m;

	if (w.count == OUTBOX_CAP)
		return NULL;
	m = &w.box[(w.head + w.count) % OUTBOX_CAP];
	w.count++;
	memset(m, 0, sizeof(*m));
	m->version = DM_VERSION;
	m->type = (uint8_t)type;
	m->sensor = (uint8_t)w.sensor;
	m->gen = w.gen;
	m->seq = w.seq++;
	m->safe_ns = w.safe;
	return m;
}

/* Readings always fit: callers check free slots before reading edges. */
static void push_reading(uint64_t t, enum cls_state st, enum dm_kind kind,
			 uint64_t seqno)
{
	struct dm_msg *m = push(DM_READING);

	if (!m)
		return;
	m->t_event_ns = t;
	m->state = (uint8_t)st;
	m->kind = (uint8_t)kind;
	m->line_seqno = (uint32_t)seqno;
	w.readings++;
}

static void push_error(enum dm_error code, int fatal)
{
	struct dm_msg *m = push(DM_ERROR);

	if (m) {
		m->kind = (uint8_t)code;
		m->fatal = (uint8_t)(fatal != 0);
	}
}

static void fill_progress(struct dm_msg *m)
{
	m->safe_ns = w.safe;
	m->edges = w.edges;
	m->readings = w.readings;
	m->lost = w.lost;
	m->resyncs = w.resyncs;
}

static void push_progress(void)
{
	struct dm_msg *tail = w.count ?
		&w.box[(w.head + w.count - 1) % OUTBOX_CAP] : NULL;
	struct dm_msg *m;

	if (tail && tail->type == DM_PROGRESS) {
		fill_progress(tail); /* nothing queued behind it */
		return;
	}
	if (outbox_free() <= 2)
		return; /* keep room for ERROR and BYE; promise can wait */
	m = push(DM_PROGRESS);
	if (m)
		fill_progress(m);
}

static void set_safe(uint64_t s)
{
	if (s > w.safe)
		w.safe = s;
}

/*
 * Send what the socket will take now. Returns 0, or -1 if the hub is
 * gone (any error other than "would block").
 */
static int flush(void)
{
	while (w.count > 0) {
		ssize_t n = send(SOCK_FD, &w.box[w.head], sizeof(struct dm_msg),
				 MSG_DONTWAIT | MSG_NOSIGNAL);

		if (n == (ssize_t)sizeof(struct dm_msg)) {
			w.head = (w.head + 1) % OUTBOX_CAP;
			w.count--;
			w.blocked = 0;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			if (!w.blocked) {
				w.blocked = 1;
				w.blocked_since = mono_now();
			}
			return 0;
		}
		return -1; /* EPIPE, ECONNRESET, ...: hub closed its end */
	}
	return 0;
}

/*
 * Before exiting: try to deliver what is queued (BYE or a fatal ERROR)
 * for at most EXIT_FLUSH_NS. Gives up at once if the hub is gone.
 */
static void flush_before_exit(void)
{
	uint64_t deadline = mono_now() + EXIT_FLUSH_NS;

	while (w.count > 0 && flush() == 0) {
		uint64_t now = mono_now();
		struct pollfd p = { .fd = SOCK_FD, .events = POLLOUT };

		if (now >= deadline)
			return;
		if (poll(&p, 1, (int)((deadline - now) / 1000000ull) + 1) < 0 &&
		    errno != EINTR)
			return;
		if (p.revents & (POLLHUP | POLLERR | POLLNVAL))
			return;
	}
}

/* ---- edges ---- */

/*
 * Report a batch of edges. A seqno gap (lost events) or an edge whose
 * direction repeats the current state (its opposite edge was missed)
 * makes the state unreliable from the last good edge on: RESYNC unknown
 * at L, then the new edge's state at its own timestamp. Timestamps are
 * never changed.
 */
static void process_edges(const struct line_event *ev, int n)
{
	for (int i = 0; i < n; i++) {
		enum cls_state st = state_for_level(ev[i].rising);
		int gap = w.have_seqno && ev[i].seqno != w.last_seqno + 1;
		int repeat = !gap && w.state != CLS_UNKNOWN && st == w.state;

		w.edges++;
		if (gap)
			w.lost += ev[i].seqno > w.last_seqno + 1 ?
				(uint32_t)(ev[i].seqno - w.last_seqno - 1) : 1;
		else if (repeat)
			w.lost++; /* at least one opposite edge is missing */
		w.have_seqno = 1;
		w.last_seqno = ev[i].seqno;
		if (!w.have_edge_ns || ev[i].ts_ns > w.max_edge_ns)
			w.max_edge_ns = ev[i].ts_ns;
		w.have_edge_ns = 1;

		if ((gap || repeat) && w.state != CLS_UNKNOWN) {
			push_reading(w.last_good_ns, CLS_UNKNOWN, DM_RESYNC,
				     ev[i].seqno);
			push_error(DM_ERR_EVENTS_LOST, 0);
			w.resyncs++;
			w.state = CLS_UNKNOWN;
		}
		if (st != w.state) {
			push_reading(ev[i].ts_ns, st, DM_EDGE, ev[i].seqno);
			w.state = st;
			w.last_good_ns = ev[i].ts_ns;
		}
	}
}

/* ---- startup ---- */

/* Sleep until CLOCK_MONOTONIC reaches t. Returns 1 if a stop came in. */
static int sleep_until(uint64_t t)
{
	struct timespec ts = {
		.tv_sec = (time_t)(t / 1000000000ull),
		.tv_nsec = (long)(t % 1000000000ull),
	};

	while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) ==
	       EINTR) {
		if (stop_requested)
			return 1;
	}
	return 0;
}

/*
 * Read the level in a clean window (DESIGN.md "Startup"): T1, level, T2;
 * wait until T2 + Q so edges up to T2 are queued; edges before T1 are
 * already in the level; any edge in [T1, T2] means the level cannot be
 * trusted, so try again (3 tries), then report INITIAL unknown. Edges
 * after T2 are reported after INITIAL. Returns 0, 1 if stopped, -1 on a
 * read error.
 */
static int startup(void)
{
	struct line_event keep[STARTUP_KEEP], ev[EVENT_BATCH];
	uint64_t t2 = 0;
	int nkeep = 0;

	for (int try = 0; try < STARTUP_TRIES; try++) {
		uint64_t t1 = mono_now();
		int level = line_get_value(w.line);
		int disturbed = 0, batches = 0;

		t2 = mono_now();
		if (level < 0)
			return -1;
		if (sleep_until(t2 + w.margin_ns))
			return 1;
		nkeep = 0;
		for (;;) {
			int n = line_read_events(w.line, ev, EVENT_BATCH);

			if (n < 0)
				return -1;
			if (n == 0)
				break;
			w.edges += (uint32_t)n;
			for (int i = 0; i < n; i++) {
				if (ev[i].ts_ns > t2 && nkeep < STARTUP_KEEP &&
				    !disturbed) {
					keep[nkeep++] = ev[i];
					continue;
				}
				if (ev[i].ts_ns >= t1)
					disturbed = 1; /* in window, or too many */
				w.have_seqno = 1; /* baseline for gap checks */
				w.last_seqno = ev[i].seqno;
			}
			if (++batches >= STARTUP_DRAIN_MAX) {
				disturbed = 1; /* still flooding */
				break;
			}
		}
		if (!disturbed) {
			w.state = state_for_level(level);
			w.last_good_ns = t2;
			push_reading(t2, w.state, DM_INITIAL, 0);
			w.edges -= (uint32_t)nkeep; /* counted again below */
			process_edges(keep, nkeep);
			return 0;
		}
		/* Kept edges belong to a discarded window: baseline past them. */
		if (nkeep > 0)
			w.last_seqno = keep[nkeep - 1].seqno;
	}
	w.state = CLS_UNKNOWN;
	w.last_good_ns = t2;
	push_reading(t2, CLS_UNKNOWN, DM_INITIAL, 0);
	push_error(DM_ERR_STARTUP_UNSTABLE, 0);
	return 0;
}

/* ---- main loop ---- */

/* Returns an exit status. */
static int run(void)
{
	uint64_t next_progress = 0; /* send one right after startup */
	struct line_event ev[EVENT_BATCH];

	while (!stop_requested) {
		uint64_t now = mono_now(), wake = next_progress;
		unsigned spare = outbox_free();
		int max_ev = spare > SLOTS_RESERVED ?
			(int)((spare - SLOTS_RESERVED) / SLOTS_PER_EDGE) : 0;
		int watch = max_ev > 0;
		int timeout_ms, pr;
		unsigned readings_before = w.readings;
		struct pollfd pfd[2] = {
			{ .fd = SOCK_FD, .events = w.count ? POLLOUT : 0 },
			{ .fd = watch ? line_fd(w.line) : -1, .events = POLLIN },
		};

		if (max_ev > EVENT_BATCH)
			max_ev = EVENT_BATCH;
		if (w.blocked && w.blocked_since + w.hub_timeout_ns < wake)
			wake = w.blocked_since + w.hub_timeout_ns;
		timeout_ms = wake > now ?
			(int)((wake - now + 999999ull) / 1000000ull) : 0;

		pr = poll(pfd, 2, timeout_ms);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			push_error(DM_ERR_GPIO_READ, 1);
			flush_before_exit();
			return EXIT_SENSOR;
		}
		if (pfd[0].revents & (POLLHUP | POLLERR | POLLNVAL))
			return EXIT_HUB;

		if (watch) {
			if (pfd[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
				push_error(DM_ERR_GPIO_READ, 1);
				flush_before_exit();
				return EXIT_SENSOR;
			}
			struct pollfd lp = { .fd = line_fd(w.line),
					     .events = POLLIN };
			uint64_t t_check;

			if (pfd[1].revents & POLLIN) {
				int n = line_read_events(w.line, ev, max_ev);

				if (n < 0) {
					push_error(DM_ERR_GPIO_READ, 1);
					flush_before_exit();
					return EXIT_SENSOR;
				}
				process_edges(ev, n);
				if (w.have_edge_ns)
					set_safe(w.max_edge_ns + 1);
			}
			/* Clock first, then confirm the queue is empty. */
			t_check = mono_now();
			if (poll(&lp, 1, 0) == 0 && t_check > w.margin_ns)
				set_safe(t_check - w.margin_ns);
		}

		now = mono_now();
		if (w.readings != readings_before || now >= next_progress) {
			push_progress();
			next_progress = now + w.progress_ns;
		}
		if (flush() < 0)
			return EXIT_HUB;
		if (w.blocked && w.count > 0 &&
		    mono_now() - w.blocked_since >= w.hub_timeout_ns)
			return EXIT_HUB; /* hub alive but not reading */
	}
	if (!push(DM_BYE)) {
		flush_before_exit(); /* make room, then try once more */
		push(DM_BYE);
	}
	flush_before_exit();
	return EXIT_OK;
}

/* ---- setup ---- */

/* Parse a whole number in [lo, hi]. Returns it or -1. */
static long parse_num(const char *arg, long lo, long hi)
{
	char *end;
	long v;

	errno = 0;
	v = strtol(arg, &end, 10);
	if (errno || end == arg || *end != '\0' || v < lo || v > hi)
		return -1;
	return v;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"usage: %s [-P ms] [-Q ms] [-H ms] <beam_lo|beam_hi|door> <gen>\n"
		"  Run by the hub with its SOCK_SEQPACKET socket on fd 3.\n"
		"  -P ms  progress at least this often (1-60000, default 200)\n"
		"  -Q ms  assumed kernel queueing margin (0-1000, default 10)\n"
		"  -H ms  exit if nothing can be sent this long "
		"(1-600000, default 5000)\n", prog);
}

static int install_signals(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGTERM, &sa, NULL) < 0 ||
	    sigaction(SIGINT, &sa, NULL) < 0)
		return -1;
	sa.sa_handler = SIG_IGN; /* MSG_NOSIGNAL covers sends; belt and braces */
	return sigaction(SIGPIPE, &sa, NULL);
}

int main(int argc, char **argv)
{
	long p_ms = 200, q_ms = 10, h_ms = 5000, gen;
	int opt, type = 0, code = 0, ret;
	socklen_t len = sizeof(type);
	char consumer[32];
	struct dm_msg *hello;

	while ((opt = getopt(argc, argv, "P:Q:H:")) != -1) {
		switch (opt) {
		case 'P': p_ms = parse_num(optarg, 1, 60000); break;
		case 'Q': q_ms = parse_num(optarg, 0, 1000); break;
		case 'H': h_ms = parse_num(optarg, 1, 600000); break;
		default: usage(argv[0]); return EXIT_USAGE;
		}
		if (p_ms < 0 || q_ms < 0 || h_ms < 0) {
			fprintf(stderr, "%s: bad -%c value '%s'\n", argv[0],
				opt, optarg);
			return EXIT_USAGE;
		}
	}
	if (argc - optind != 2) {
		usage(argv[0]);
		return EXIT_USAGE;
	}
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		if (strcmp(argv[optind], sensors[s].name) == 0) {
			w.def = &sensors[s];
			w.sensor = (enum cls_sensor)s;
		}
	}
	gen = parse_num(argv[optind + 1], 1, LONG_MAX);
	if (!w.def || gen < 1 || (unsigned long)gen > UINT32_MAX) {
		usage(argv[0]);
		return EXIT_USAGE;
	}
	w.gen = (uint32_t)gen;
	w.progress_ns = (uint64_t)p_ms * 1000000ull;
	w.margin_ns = (uint64_t)q_ms * 1000000ull;
	w.hub_timeout_ns = (uint64_t)h_ms * 1000000ull;
	w.state = CLS_UNKNOWN;

	if (getsockopt(SOCK_FD, SOL_SOCKET, SO_TYPE, &type, &len) < 0 ||
	    type != SOCK_SEQPACKET) {
		fprintf(stderr, "%s: fd %d must be the hub's SOCK_SEQPACKET "
			"socket\n", argv[0], SOCK_FD);
		return EXIT_USAGE;
	}
	if (install_signals() < 0) {
		perror("sigaction");
		return EXIT_USAGE;
	}

	hello = push(DM_HELLO);
	hello->pid = (uint32_t)getpid();
	hello->gpio = w.def->gpio;
	hello->debounce_us = (uint32_t)w.def->debounce_us;
	if (flush() < 0)
		return EXIT_HUB;

	snprintf(consumer, sizeof(consumer), "sensord-%s", w.def->name);
	w.line = line_open(w.def, consumer, &code);
	if (!w.line) {
		fprintf(stderr, "%s: %s GPIO%u: request failed (line busy or "
			"no permission?)\n", argv[0], w.def->name, w.def->gpio);
		push_error((enum dm_error)code, 1);
		flush_before_exit();
		return EXIT_SENSOR;
	}

	ret = startup();
	if (ret < 0) {
		push_error(DM_ERR_GPIO_READ, 1);
		flush_before_exit();
		ret = EXIT_SENSOR;
	} else if (ret > 0) {
		push(DM_BYE);
		flush_before_exit();
		ret = EXIT_OK;
	} else {
		ret = run();
	}
	line_close(w.line);
	close(SOCK_FD);
	return ret;
}
