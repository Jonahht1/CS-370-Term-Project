/*
 * test_order.c - unit tests for the hub's event-ordering module.
 *
 * SYNTHETIC DATA: every message, fork time, exit, and clock reading in
 * this file is hand-written to exercise one ordering rule. Nothing was
 * recorded from real sensors or real worker processes, and passing these
 * tests says nothing about real timing on the Pi or about classification
 * accuracy in a doorway. Times are in milliseconds (MS()). Classifier
 * thresholds are the uncalibrated defaults (quiet 1000 ms, min block
 * 30 ms, max episode 30 s); ordering timeouts are the defaults (3 s).
 *
 * The harness plays three workers. Each helper builds the message a
 * well-behaved worker would send (seq and safe_ns tracked per sensor), and
 * the hub receive time rx is kept increasing and never before the times
 * in the message. Every record the module emits is captured in outs[].
 *
 * Exit status is 0 only if every check passes.
 */
#include "order.h"

#include <stdio.h>
#include <string.h>

#define MS(x) ((uint64_t)(x) * 1000000ull)

#define LO   CLS_BEAM_LO
#define HI   CLS_BEAM_HI
#define DOOR CLS_DOOR
#define BLOCKED CLS_ACTIVE
#define CLEAR   CLS_INACTIVE
#define OPENED  CLS_ACTIVE
#define CLOSED  CLS_INACTIVE
#define UNKNOWN CLS_UNKNOWN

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

#define MAX_OUTS 4096
static struct ord_out outs[MAX_OUTS];
static unsigned nout;
static int outs_overflowed;

static void capture(void *ctx, const struct ord_out *out)
{
	(void)ctx;
	if (nout < MAX_OUTS)
		outs[nout++] = *out;
	else
		outs_overflowed = 1;
}

static struct ord o;

/* What each simulated worker has sent so far. */
static struct {
	uint32_t gen, seq;
	uint64_t safe;
} tw[CLS_NUM_SENSORS];

static uint64_t rx_clock;

static uint64_t next_rx(uint64_t not_before)
{
	if (rx_clock < not_before)
		rx_clock = not_before;
	rx_clock += 1000; /* 1 us */
	return rx_clock;
}

static void clear_outs(void)
{
	nout = 0;
	outs_overflowed = 0;
}

/* Deliver a message exactly as given (for stale and malformed ones). */
static void send_raw(enum cls_sensor s, const struct dm_msg *m)
{
	uint64_t floor = m->safe_ns;

	if (m->type == DM_READING && m->t_event_ns > floor)
		floor = m->t_event_ns;
	CHECK(ord_message(&o, s, m, next_rx(floor)) == 0);
}

static struct dm_msg make(enum cls_sensor s, enum dm_type type)
{
	struct dm_msg m;

	memset(&m, 0, sizeof(m));
	m.version = DM_VERSION;
	m.type = (uint8_t)type;
	m.sensor = (uint8_t)s;
	m.gen = tw[s].gen;
	m.seq = tw[s].seq++;
	m.safe_ns = tw[s].safe;
	return m;
}

static void start(enum cls_sensor s, uint32_t gen, uint64_t t_fork)
{
	CHECK(ord_worker_started(&o, s, gen, t_fork) == 0);
	tw[s].gen = gen;
	tw[s].seq = 0;
	tw[s].safe = 0;
}

static void hello(enum cls_sensor s)
{
	struct dm_msg m = make(s, DM_HELLO);

	send_raw(s, &m);
}

static void reading(enum cls_sensor s, uint64_t t, enum cls_state st,
		    enum dm_kind kind)
{
	struct dm_msg m = make(s, DM_READING);

	m.t_event_ns = t;
	m.state = (uint8_t)st;
	m.kind = (uint8_t)kind;
	send_raw(s, &m);
}

static void edge(enum cls_sensor s, uint64_t t, enum cls_state st)
{
	reading(s, t, st, DM_EDGE);
}

static void progress(enum cls_sensor s, uint64_t safe)
{
	struct dm_msg m;

	tw[s].safe = safe;
	m = make(s, DM_PROGRESS);
	send_raw(s, &m);
}

static void progress_all(uint64_t safe)
{
	for (int s = 0; s < CLS_NUM_SENSORS; s++)
		progress(s, safe);
}

/*
 * Fresh module, all three workers started (gen 1, fork at 0), each
 * reporting INITIAL clear/closed at 1 ms and promising 2 ms. Outputs are
 * cleared afterwards, so tests see only their own.
 */
static void setup(void)
{
	struct cls_config ccfg;
	struct ord_config ocfg;

	cls_default_config(&ccfg);
	ord_default_config(&ocfg);
	CHECK(ord_init(&o, &ccfg, &ocfg, capture, NULL) == 0);
	memset(tw, 0, sizeof(tw));
	rx_clock = 0;
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		start(s, 1, 0);
		hello(s);
		reading(s, MS(1), CLS_INACTIVE, DM_INITIAL);
	}
	progress_all(MS(2));
	CHECK(o.tc == MS(2));
	clear_outs();
}

/* ---- queries over captured outputs ---- */

static unsigned count(enum ord_out_type type)
{
	unsigned n = 0;

	for (unsigned i = 0; i < nout; i++)
		n += outs[i].type == type;
	return n;
}

/* Index of the APPLIED record for (s, t, state, origin), or -1. */
static int applied_at(enum cls_sensor s, uint64_t t, enum cls_state st,
		      enum ord_origin origin)
{
	for (unsigned i = 0; i < nout; i++) {
		const struct ord_out *r = &outs[i];

		if (r->type == ORD_OUT_APPLIED && r->sensor == s &&
		    r->u.applied.t_ns == t && r->u.applied.state == st &&
		    r->u.applied.origin == origin)
			return (int)i;
	}
	return -1;
}

/* Was anything applied for sensor s with this time? */
static int any_applied_at(enum cls_sensor s, uint64_t t)
{
	for (unsigned i = 0; i < nout; i++) {
		if (outs[i].type == ORD_OUT_APPLIED && outs[i].sensor == s &&
		    outs[i].u.applied.t_ns == t)
			return 1;
	}
	return 0;
}

/* Number of APPLIED records for sensor s with a state other than st. */
static unsigned applied_other_than(enum cls_sensor s, enum cls_state st)
{
	unsigned n = 0;

	for (unsigned i = 0; i < nout; i++) {
		n += outs[i].type == ORD_OUT_APPLIED && outs[i].sensor == s &&
		     outs[i].u.applied.state != st;
	}
	return n;
}

static const struct ord_out *first(enum ord_out_type type)
{
	for (unsigned i = 0; i < nout; i++) {
		if (outs[i].type == type)
			return &outs[i];
	}
	return NULL;
}

static const struct ord_out *last(enum ord_out_type type)
{
	for (unsigned i = nout; i > 0; i--) {
		if (outs[i - 1].type == type)
			return &outs[i - 1];
	}
	return NULL;
}

/* ---- tests ---- */

/*
 * DESIGN.md example 1. beam_hi's block at 1000 is still in transit while
 * beam_lo has reported its block at 1000 and promised past it. W must stop
 * at beam_hi's promise (990), so nothing is fed until beam_hi's reading
 * arrives; then both are fed, beam_lo first (same time, lower sensor).
 */
static void test_delayed_messages(void)
{
	const struct ord_out *ep;
	int ilo, ihi;

	setup();
	edge(LO, MS(1000), BLOCKED);
	progress(LO, MS(1040));
	progress(HI, MS(990));
	progress(DOOR, MS(1100));
	CHECK(o.tc == MS(990));
	CHECK(count(ORD_OUT_APPLIED) == 0); /* beam_lo held back */

	edge(HI, MS(1000), BLOCKED); /* the delayed message */
	CHECK(count(ORD_OUT_APPLIED) == 0);
	progress(HI, MS(1045));
	CHECK(o.tc == MS(1040));
	ilo = applied_at(LO, MS(1000), BLOCKED, ORD_ORIGIN_WORKER);
	ihi = applied_at(HI, MS(1000), BLOCKED, ORD_ORIGIN_WORKER);
	CHECK(ilo >= 0 && ihi > ilo);
	CHECK(count(ORD_OUT_TIMING_FAULT) == 0);

	edge(LO, MS(1100), CLEAR);
	edge(HI, MS(1100), CLEAR);
	progress_all(MS(2100)); /* quiet deadline 1100 + 1000 */
	ep = last(ORD_OUT_EPISODE);
	CHECK(ep != NULL);
	if (ep) {
		CHECK(ep->u.episode.ep.cls == CLS_HUMAN_SIZED);
		CHECK(ep->u.episode.ep.both_ns == MS(100));
		CHECK(ep->u.episode.decision_ns == MS(2100));
		CHECK(ep->u.episode.id == 1);
	}
}

/*
 * A reading at exactly a worker's promise is not late (the promise is
 * exclusive), and is not fed while W equals its time. Equal-time readings
 * from all three sensors are fed in sensor order once W passes them.
 */
static void test_equal_times_at_boundary(void)
{
	int ilo, ihi, idoor;

	setup();
	progress_all(MS(1000));
	CHECK(o.tc == MS(1000));
	edge(LO, MS(1000), BLOCKED);  /* t == safe_ns: allowed */
	edge(DOOR, MS(1000), OPENED); /* arrives before beam_hi's */
	edge(HI, MS(1000), BLOCKED);
	CHECK(count(ORD_OUT_TIMING_FAULT) == 0);
	CHECK(count(ORD_OUT_APPLIED) == 0); /* t == W: not yet */
	progress_all(MS(1001));
	ilo = applied_at(LO, MS(1000), BLOCKED, ORD_ORIGIN_WORKER);
	ihi = applied_at(HI, MS(1000), BLOCKED, ORD_ORIGIN_WORKER);
	idoor = applied_at(DOOR, MS(1000), OPENED, ORD_ORIGIN_WORKER);
	CHECK(ilo >= 0 && ihi > ilo && idoor > ihi);
}

/*
 * The classifier counts an event at exactly an episode's deadline as
 * after it. A tick to W = deadline reports the episode, and a reading at
 * t = W that arrives later starts a new episode instead of being late.
 */
static void test_tick_at_boundary(void)
{
	const struct ord_out *ep;

	setup();
	edge(LO, MS(100), BLOCKED);
	edge(LO, MS(200), CLEAR);
	progress_all(MS(1200)); /* deadline 200 + 1000 */
	CHECK(count(ORD_OUT_EPISODE) == 1);
	ep = last(ORD_OUT_EPISODE);
	CHECK(ep && ep->u.episode.ep.cls == CLS_PET_SIZED &&
	      ep->u.episode.decision_ns == MS(1200));

	edge(LO, MS(1200), BLOCKED); /* at W, after the tick */
	CHECK(count(ORD_OUT_TIMING_FAULT) == 0);
	edge(LO, MS(1300), CLEAR);
	progress_all(MS(2300));
	CHECK(count(ORD_OUT_EPISODE) == 2);
	ep = last(ORD_OUT_EPISODE);
	CHECK(ep && ep->u.episode.ep.start_ns == MS(1200) &&
	      ep->u.episode.ep.cls == CLS_PET_SIZED);
}

/*
 * Quiet period: no readings arrive, only PROGRESS. The episode is reported
 * exactly when every worker has promised past its deadline, and never by
 * the hub's own clock while workers are live.
 */
static void test_quiet_completion(void)
{
	const struct ord_out *ep;

	setup();
	edge(LO, MS(100), BLOCKED);
	edge(LO, MS(300), CLEAR);
	progress_all(MS(500));
	CHECK(count(ORD_OUT_EPISODE) == 0);

	/* Hub clock far ahead, but workers are live: W rules. */
	CHECK(ord_check(&o, rx_clock + MS(2000)) == 0);
	CHECK(count(ORD_OUT_EPISODE) == 0);
	CHECK(o.tc == MS(500));

	progress(LO, MS(1300));
	progress(HI, MS(1300));
	progress(DOOR, MS(1299)); /* one worker 1 ms short */
	CHECK(count(ORD_OUT_EPISODE) == 0);
	progress(DOOR, MS(1300));
	CHECK(count(ORD_OUT_EPISODE) == 1);
	ep = last(ORD_OUT_EPISODE);
	CHECK(ep && ep->u.episode.ep.cls == CLS_PET_SIZED &&
	      ep->u.episode.ep.lo_ns == MS(200) &&
	      ep->u.episode.decision_ns == MS(1300));
}

/*
 * DESIGN.md example 3. beam_hi dies after reporting a block. Its received
 * reading is still fed, then the hub's unknown marker at U = 7005; the
 * other sensors keep W moving. The restart's INITIAL is the only source
 * of beam_hi's next state, and a beam blocked at restart is held. The
 * episode overlapping the gap is degraded and uncertain; a later episode
 * with fresh readings is classified normally.
 */
static void test_failure_and_restart(void)
{
	const struct ord_out *f, *ep;
	int ireal, imark;

	setup();
	progress(HI, MS(7000));
	edge(HI, MS(7005), BLOCKED);
	progress(LO, MS(7100));
	progress(DOOR, MS(7100));
	CHECK(ord_worker_exited(&o, HI, 1) == 0); /* kill -9 */
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == HI && f->gen == 1 &&
	      f->u.failed.reason == ORD_R_EXITED &&
	      f->u.failed.unknown_ns == MS(7005) && f->u.failed.kill == 0 &&
	      f->u.failed.readings_kept == 1);
	CHECK(ord_worker_exited(&o, HI, 1) == 0); /* waitpid too: no-op */
	CHECK(count(ORD_OUT_WORKER_FAILED) == 1);

	progress(LO, MS(7200));
	progress(DOOR, MS(7200));
	CHECK(o.tc == MS(7200)); /* beam_hi no longer holds W back */
	ireal = applied_at(HI, MS(7005), BLOCKED, ORD_ORIGIN_WORKER);
	imark = applied_at(HI, MS(7005), UNKNOWN, ORD_ORIGIN_HUB);
	CHECK(ireal >= 0 && imark > ireal);

	/* Restart: beam_hi rejoins W at its fork time. */
	start(HI, 2, MS(7800));
	progress(LO, MS(9000));
	progress(DOOR, MS(9000));
	CHECK(o.tc == MS(7800));
	hello(HI);
	reading(HI, MS(7812), BLOCKED, DM_INITIAL);
	progress(HI, MS(8100));
	CHECK(applied_at(HI, MS(7812), BLOCKED, ORD_ORIGIN_WORKER) >= 0);
	/* Between the failure and the INITIAL, beam_hi was only unknown. */
	CHECK(applied_other_than(HI, UNKNOWN) == 2); /* 7005 and 7812 */

	ep = last(ORD_OUT_EPISODE);
	CHECK(ep != NULL); /* quiet from 7005: decided at 8005 */
	if (ep) {
		CHECK(ep->u.episode.ep.start_ns == MS(7005));
		CHECK(ep->u.episode.ep.cls == CLS_UNCERTAIN);
		CHECK(ep->u.episode.ep.flags & CLS_FLAG_DEGRADED);
	}

	/* Recovery: held beam clears, then a clean human-sized pass. */
	edge(HI, MS(8200), CLEAR);
	edge(LO, MS(8300), BLOCKED);
	edge(HI, MS(8300), BLOCKED);
	edge(LO, MS(8400), CLEAR);
	edge(HI, MS(8400), CLEAR);
	progress(HI, MS(9400));
	progress(LO, MS(9400));
	progress(DOOR, MS(9400));
	ep = last(ORD_OUT_EPISODE);
	CHECK(ep && ep->u.episode.ep.start_ns == MS(8300) &&
	      ep->u.episode.ep.cls == CLS_HUMAN_SIZED &&
	      ep->u.episode.ep.flags == 0);
}

/*
 * A stalled worker is failed by ord_check() (kill needed). Messages from
 * that instance that arrive afterwards, and after its replacement starts,
 * are discarded as stale and change nothing.
 */
static void test_stale_old_instance(void)
{
	const struct ord_out *f;
	struct dm_msg old;
	unsigned discards_before;

	setup();
	progress(HI, MS(500));
	progress(LO, MS(3600));
	progress(DOOR, MS(3600));
	CHECK(ord_check(&o, MS(3600)) == 0);
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == HI && f->u.failed.reason == ORD_R_STALL &&
	      f->u.failed.kill == 1 && f->u.failed.unknown_ns == MS(500));
	CHECK(applied_at(HI, MS(500), UNKNOWN, ORD_ORIGIN_HUB) >= 0);

	/* Still in the old socket buffer: gen 1, next seq. */
	old = make(HI, DM_READING);
	old.t_event_ns = MS(600);
	old.state = BLOCKED;
	old.kind = DM_EDGE;
	send_raw(HI, &old);
	CHECK(last(ORD_OUT_DISCARDED) &&
	      last(ORD_OUT_DISCARDED)->u.discarded.reason == ORD_R_STALE);
	CHECK(!any_applied_at(HI, MS(600)));

	start(HI, 2, MS(3700));
	hello(HI);
	reading(HI, MS(3710), CLEAR, DM_INITIAL);
	progress(HI, MS(3800));
	progress(LO, MS(3800));
	progress(DOOR, MS(3800));
	CHECK(applied_at(HI, MS(3710), CLEAR, ORD_ORIGIN_WORKER) >= 0);

	discards_before = count(ORD_OUT_DISCARDED);
	old.seq++;
	old.t_event_ns = MS(3790);
	send_raw(HI, &old); /* gen 1 again, now that gen 2 runs */
	CHECK(count(ORD_OUT_DISCARDED) == discards_before + 1);
	CHECK(last(ORD_OUT_DISCARDED)->u.discarded.reason == ORD_R_STALE);
	CHECK(!any_applied_at(HI, MS(3790)));
	CHECK(count(ORD_OUT_WORKER_FAILED) == 1); /* gen 2 unaffected */
	CHECK(o.cls.state[HI] == CLEAR);
}

/*
 * Overflow with proven readings: beam_lo floods (with progress) while the
 * door worker lags. When the queue is full the laggard (door) is dropped:
 * unknown at T_c, kill needed. W then advances and every beam_lo reading
 * is fed. The queue never exceeds its capacity.
 */
static void test_overflow_drops_laggard(void)
{
	const struct ord_out *f;
	int bounded = 1;
	unsigned n_lo;

	setup();
	progress(HI, MS(100000));
	for (unsigned i = 0; i <= ORD_QUEUE_CAP; i++) {
		uint64_t t = MS(10) + MS(i);

		edge(LO, t, i % 2 ? CLEAR : BLOCKED);
		progress(LO, t + MS(1) / 2);
		if (o.qlen > ORD_QUEUE_CAP)
			bounded = 0;
	}
	CHECK(bounded);
	CHECK(o.n.overflows == 1);
	f = first(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == DOOR && f->u.failed.reason == ORD_R_OVERFLOW &&
	      f->u.failed.kill == 1 && f->u.failed.readings_kept == 0 &&
	      f->u.failed.unknown_ns == MS(2));
	CHECK(count(ORD_OUT_WORKER_FAILED) == 1);
	CHECK(applied_at(DOOR, MS(2), UNKNOWN, ORD_ORIGIN_HUB) >= 0);
	n_lo = 0;
	for (unsigned i = 0; i < nout; i++)
		n_lo += outs[i].type == ORD_OUT_APPLIED && outs[i].sensor == LO;
	CHECK(n_lo == ORD_QUEUE_CAP + 1); /* none lost */
	CHECK(count(ORD_OUT_DISCARDED) == 0);
	CHECK(!outs_overflowed);
}

/*
 * Overflow caused by the flooding worker itself: beam_lo sends readings
 * with no progress, so it is the laggard. It is dropped, its unfed
 * readings are discarded (reported with their original times), and the
 * sensor is unknown from T_c. Nothing invents a state for it.
 */
static void test_overflow_drops_flooder(void)
{
	const struct ord_out *f;

	setup();
	progress(HI, MS(100000));
	progress(DOOR, MS(100000));
	for (unsigned i = 0; i <= ORD_QUEUE_CAP; i++)
		edge(LO, MS(10) + MS(i), i % 2 ? CLEAR : BLOCKED);
	CHECK(o.qlen == 0);
	f = first(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == LO && f->u.failed.reason == ORD_R_OVERFLOW &&
	      f->u.failed.unknown_ns == MS(2));
	CHECK(count(ORD_OUT_DISCARDED) == ORD_QUEUE_CAP + 1);
	CHECK(applied_other_than(LO, UNKNOWN) == 0);
	CHECK(o.cls.state[LO] == UNKNOWN);
}

/*
 * DESIGN.md example 2. A reading arrives for a time the classifier has
 * already passed. It is reported with its original timestamp and never
 * fed. Episode 1, decided at 1200 >= 1150, is invalidated; the open
 * episode becomes uncertain because the sensor is unknown from T_c; the
 * worker must be killed and restarted, and only its fresh INITIAL brings
 * the sensor back.
 */
static void test_late_after_advance(void)
{
	const struct ord_out *r, *ep;

	setup();
	edge(LO, MS(100), BLOCKED);
	edge(LO, MS(200), CLEAR);
	progress_all(MS(1300));
	CHECK(count(ORD_OUT_EPISODE) == 1); /* id 1, decided at 1200 */

	edge(HI, MS(4000), BLOCKED); /* open episode from 4000 */
	progress_all(MS(5000));
	CHECK(o.tc == MS(5000));
	clear_outs();

	edge(LO, MS(1150), BLOCKED); /* late: below promise and T_c */
	r = first(ORD_OUT_TIMING_FAULT);
	CHECK(r && r->sensor == LO && r->u.fault.t_event_ns == MS(1150) &&
	      r->u.fault.promise_ns == MS(5000) &&
	      r->u.fault.cls_ns == MS(5000) && r->u.fault.affects_results);
	r = first(ORD_OUT_INVALIDATE);
	CHECK(r && r->u.invalidate.from_ns == MS(1150) &&
	      r->u.invalidate.through_id == 1 &&
	      r->u.invalidate.cls_ns == MS(5000));
	r = first(ORD_OUT_DISCARDED);
	CHECK(r && r->u.discarded.reason == ORD_R_TIMING &&
	      r->u.discarded.t_event_ns == MS(1150));
	r = first(ORD_OUT_WORKER_FAILED);
	CHECK(r && r->sensor == LO && r->u.failed.reason == ORD_R_TIMING &&
	      r->u.failed.kill == 1 && r->u.failed.readings_kept == 0 &&
	      r->u.failed.unknown_ns == MS(5000));
	CHECK(!any_applied_at(LO, MS(1150)));

	progress(HI, MS(5100));
	progress(DOOR, MS(5100));
	CHECK(applied_at(LO, MS(5000), UNKNOWN, ORD_ORIGIN_HUB) >= 0);
	CHECK(applied_other_than(LO, UNKNOWN) == 0); /* nothing invented */
	CHECK(o.cls.state[LO] == UNKNOWN);

	edge(HI, MS(5200), CLEAR);
	progress(HI, MS(6300));
	progress(DOOR, MS(6300));
	ep = last(ORD_OUT_EPISODE);
	CHECK(ep && ep->u.episode.ep.start_ns == MS(4000) &&
	      ep->u.episode.ep.cls == CLS_UNCERTAIN &&
	      (ep->u.episode.ep.flags & CLS_FLAG_DEGRADED));
	CHECK(count(ORD_OUT_INVALIDATE) == 1);

	start(LO, 2, MS(6400));
	hello(LO);
	reading(LO, MS(6410), CLEAR, DM_INITIAL);
	progress(LO, MS(6500));
	progress(HI, MS(6500));
	progress(DOOR, MS(6500));
	CHECK(applied_at(LO, MS(6410), CLEAR, ORD_ORIGIN_WORKER) >= 0);
	CHECK(o.cls.state[LO] == CLEAR);
}

/*
 * A late reading older than a NEWER reading of the same sensor that was
 * already fed. beam_lo's block at 4980 is applied; then its clear at 4970
 * arrives. The clear must not overwrite the newer block: it is never fed,
 * the sensor goes unknown at T_c (not clear), and with no episode
 * reported yet there is nothing to invalidate. The open episode that
 * started at 4980 ends degraded and uncertain.
 */
static void test_late_older_than_newer_fed(void)
{
	const struct ord_out *r, *ep;
	int iblock, imark;

	setup();
	edge(LO, MS(4980), BLOCKED);
	progress_all(MS(5000));
	CHECK(applied_at(LO, MS(4980), BLOCKED, ORD_ORIGIN_WORKER) >= 0);

	edge(LO, MS(4970), CLEAR);
	r = first(ORD_OUT_TIMING_FAULT);
	CHECK(r && r->u.fault.t_event_ns == MS(4970) &&
	      r->u.fault.promise_ns == MS(5000) && r->u.fault.affects_results);
	CHECK(count(ORD_OUT_INVALIDATE) == 0);
	CHECK(!any_applied_at(LO, MS(4970)));

	progress(HI, MS(6100));
	progress(DOOR, MS(6100));
	iblock = applied_at(LO, MS(4980), BLOCKED, ORD_ORIGIN_WORKER);
	imark = applied_at(LO, MS(5000), UNKNOWN, ORD_ORIGIN_HUB);
	CHECK(iblock >= 0 && imark > iblock);
	CHECK(applied_at(LO, MS(4970), CLEAR, ORD_ORIGIN_WORKER) < 0);
	CHECK(o.cls.state[LO] == UNKNOWN); /* not the stale "clear" */

	ep = last(ORD_OUT_EPISODE);
	CHECK(ep && ep->u.episode.ep.start_ns == MS(4980) &&
	      ep->u.episode.ep.cls == CLS_UNCERTAIN &&
	      (ep->u.episode.ep.flags & CLS_FLAG_DEGRADED));
}

/*
 * The assumed timing margin Q is violated, but T_c has not passed the
 * reading: beam_lo promised 1000, then reported a block stamped 995
 * (the kernel was slower than Q). It is a timing fault with its original
 * time kept; since nothing at or after 995 was fed yet it is fed in order
 * and the episode's times use 995, not 1000. No worker is failed.
 */
static void test_margin_violation_before_tc(void)
{
	const struct ord_out *r, *ep;

	setup();
	progress(LO, MS(1000));
	progress(HI, MS(900));
	progress(DOOR, MS(2000));
	CHECK(o.tc == MS(900));

	edge(LO, MS(995), BLOCKED);
	r = first(ORD_OUT_TIMING_FAULT);
	CHECK(r && r->u.fault.t_event_ns == MS(995) &&
	      r->u.fault.promise_ns == MS(1000) &&
	      r->u.fault.cls_ns == MS(900) && !r->u.fault.affects_results);
	CHECK(count(ORD_OUT_WORKER_FAILED) == 0);
	CHECK(count(ORD_OUT_INVALIDATE) == 0);

	edge(LO, MS(1100), CLEAR);
	progress_all(MS(2100));
	CHECK(applied_at(LO, MS(995), BLOCKED, ORD_ORIGIN_WORKER) >= 0);
	ep = last(ORD_OUT_EPISODE);
	CHECK(ep && ep->u.episode.ep.start_ns == MS(995) &&
	      ep->u.episode.ep.lo_ns == MS(105) &&
	      ep->u.episode.ep.cls == CLS_PET_SIZED);
}

/*
 * Late reading while a NEWER reading of the same sensor is still queued
 * (not fed). Both are at or after T_c, so they are fed in timestamp
 * order: the older one cannot overwrite the newer, which is applied last.
 */
static void test_late_before_newer_queued(void)
{
	int iold, inew;

	setup();
	progress(HI, MS(1000));
	progress(DOOR, MS(2000));
	edge(LO, MS(1010), BLOCKED);
	edge(LO, MS(1005), CLEAR); /* older than the queued 1010 */
	CHECK(count(ORD_OUT_TIMING_FAULT) == 1);
	CHECK(!first(ORD_OUT_TIMING_FAULT)->u.fault.affects_results);
	progress(LO, MS(1100));
	progress(HI, MS(1100));
	iold = applied_at(LO, MS(1005), CLEAR, ORD_ORIGIN_WORKER);
	inew = applied_at(LO, MS(1010), BLOCKED, ORD_ORIGIN_WORKER);
	CHECK(iold >= 0 && inew > iold);
	CHECK(o.cls.state[LO] == BLOCKED);
}

/* Malformed messages drop the worker (kill needed); nothing is fed. */
static void test_protocol_errors(void)
{
	struct dm_msg m;
	const struct ord_out *f;

	/* seq skips a number */
	setup();
	m = make(LO, DM_PROGRESS);
	m.seq++;
	m.safe_ns = MS(10);
	send_raw(LO, &m);
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == LO && f->u.failed.reason == ORD_R_PROTOCOL &&
	      f->u.failed.kill == 1);

	/* sensor field does not match the socket */
	setup();
	m = make(HI, DM_PROGRESS);
	m.sensor = LO;
	m.safe_ns = MS(10);
	send_raw(HI, &m);
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == HI && f->u.failed.reason == ORD_R_PROTOCOL);

	/* a reading stamped after the hub received it */
	setup();
	m = make(DOOR, DM_READING);
	m.t_event_ns = MS(50);
	m.state = OPENED;
	m.kind = DM_EDGE;
	CHECK(ord_message(&o, DOOR, &m, MS(40)) == 0);
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == DOOR && f->u.failed.reason == ORD_R_PROTOCOL);
	CHECK(!any_applied_at(DOOR, MS(50)));

	/* safe_ns goes backwards */
	setup();
	progress(LO, MS(100));
	tw[LO].safe = MS(90);
	m = make(LO, DM_PROGRESS);
	send_raw(LO, &m);
	CHECK(last(ORD_OUT_WORKER_FAILED) &&
	      last(ORD_OUT_WORKER_FAILED)->u.failed.reason == ORD_R_PROTOCOL);

	/* PROGRESS before INITIAL, and a reading before HELLO */
	setup();
	CHECK(ord_worker_exited(&o, HI, 1) == 0);
	start(HI, 2, o.tc);
	hello(HI);
	progress(HI, MS(10));
	CHECK(last(ORD_OUT_WORKER_FAILED)->u.failed.reason == ORD_R_PROTOCOL);
	start(HI, 3, o.tc);
	reading(HI, MS(10), CLEAR, DM_INITIAL);
	CHECK(last(ORD_OUT_WORKER_FAILED)->u.failed.reason == ORD_R_PROTOCOL);
	CHECK(count(ORD_OUT_WORKER_FAILED) == 3);
}

/*
 * Startup timeout, all-down progress, orderly BYE, and a second failure
 * before the first unknown marker was fed (SUPERSEDED).
 */
static void test_lifecycle_edges(void)
{
	struct cls_config ccfg;
	struct ord_config ocfg;
	const struct ord_out *f;

	/* A worker that never says HELLO; then every worker is down. */
	cls_default_config(&ccfg);
	ord_default_config(&ocfg);
	CHECK(ord_init(&o, &ccfg, &ocfg, capture, NULL) == 0);
	clear_outs();
	CHECK(ord_worker_started(&o, LO, 1, MS(100)) == 0);
	CHECK(ord_worker_started(&o, LO, 1, MS(100)) == -1); /* not down */
	CHECK(ord_check(&o, MS(3099)) == 0);
	CHECK(count(ORD_OUT_WORKER_FAILED) == 0);
	CHECK(ord_check(&o, MS(3100)) == 0);
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->u.failed.reason == ORD_R_STARTUP_TIMEOUT &&
	      f->u.failed.kill == 1 && f->u.failed.unknown_ns == MS(100));
	CHECK(o.tc == MS(3100)); /* all down: W = now */
	CHECK(ord_check(&o, MS(3000)) == -1); /* now before T_c */
	CHECK(ord_worker_started(&o, LO, 2, MS(3050)) == -1); /* fork < T_c */
	CHECK(ord_worker_started(&o, LO, 1, MS(3200)) == -1); /* old gen */

	/* BYE: orderly, kept, no kill. */
	setup();
	{
		struct dm_msg m = make(DOOR, DM_BYE);

		send_raw(DOOR, &m);
	}
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->sensor == DOOR && f->u.failed.reason == ORD_R_BYE &&
	      f->u.failed.kill == 0 && f->u.failed.readings_kept == 1);

	/* Superseded: beam_hi fails twice while beam_lo holds W back. */
	setup();
	progress(DOOR, MS(10000));
	progress(HI, MS(300));
	CHECK(ord_worker_exited(&o, HI, 1) == 0); /* marker at 300 */
	start(HI, 2, o.tc);
	hello(HI);
	reading(HI, MS(400), BLOCKED, DM_INITIAL);
	CHECK(ord_worker_exited(&o, HI, 2) == 0);
	f = last(ORD_OUT_WORKER_FAILED);
	CHECK(f && f->gen == 2 && f->u.failed.unknown_ns == MS(300));
	CHECK(last(ORD_OUT_DISCARDED) &&
	      last(ORD_OUT_DISCARDED)->u.discarded.reason ==
		      ORD_R_SUPERSEDED &&
	      last(ORD_OUT_DISCARDED)->u.discarded.t_event_ns == MS(400));
	progress(LO, MS(1000));
	CHECK(applied_at(HI, MS(300), UNKNOWN, ORD_ORIGIN_HUB) >= 0);
	CHECK(!any_applied_at(HI, MS(400)));
	CHECK(o.cls.state[HI] == UNKNOWN);
}

/* Memory is fixed at compile time; report it. */
static void test_bounded_memory(void)
{
	printf("      sizeof(struct ord) = %zu bytes, queue cap %d\n",
	       sizeof(struct ord), ORD_QUEUE_CAP);
	CHECK(sizeof(struct ord) < 16384);
	CHECK(sizeof(struct dm_msg) == 64);
}

struct test {
	const char *name;
	void (*fn)(void);
};

static const struct test tests[] = {
	{ "delayed messages from different workers", test_delayed_messages },
	{ "equal timestamps at the safe boundary", test_equal_times_at_boundary },
	{ "tick at an episode deadline equal to W", test_tick_at_boundary },
	{ "quiet-period completion", test_quiet_completion },
	{ "worker failure and restart", test_failure_and_restart },
	{ "stale messages from an old instance", test_stale_old_instance },
	{ "queue overflow drops the laggard", test_overflow_drops_laggard },
	{ "queue overflow drops the flooder", test_overflow_drops_flooder },
	{ "late reading after T_c advanced", test_late_after_advance },
	{ "late reading older than a newer fed one", test_late_older_than_newer_fed },
	{ "timing margin violated before T_c", test_margin_violation_before_tc },
	{ "late reading before a newer queued one", test_late_before_newer_queued },
	{ "protocol errors", test_protocol_errors },
	{ "startup timeout, BYE, superseded", test_lifecycle_edges },
	{ "bounded memory", test_bounded_memory },
};

int main(void)
{
	for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int before = failures;

		tests[i].fn();
		printf("%s  SYNTHETIC  %s\n",
		       failures == before ? "ok  " : "FAIL", tests[i].name);
	}
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
