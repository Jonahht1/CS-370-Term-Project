/*
 * order.c - merge readings from separate sensor workers into one time
 * order for the classifier. See order.h for the rules and DESIGN.md
 * section 2 for why they are what they are.
 */
#include "order.h"

#include <string.h>

_Static_assert(CLS_BEAM_LO == 0 && CLS_BEAM_HI == 1 && CLS_DOOR == 2 &&
	       CLS_NUM_SENSORS == 3, "msg.h sensor numbering");

void ord_default_config(struct ord_config *cfg)
{
	cfg->stall_ns = ORD_DEFAULT_STALL_NS;
	cfg->startup_ns = ORD_DEFAULT_STARTUP_NS;
}

int ord_init(struct ord *o, const struct cls_config *ccfg,
	     const struct ord_config *ocfg, ord_emit_fn emit, void *ctx)
{
	struct classifier cls;

	if (!emit || ocfg->stall_ns == 0 || ocfg->startup_ns == 0 ||
	    cls_init(&cls, ccfg) < 0)
		return -1;
	memset(o, 0, sizeof(*o));
	o->cls = cls;
	o->cfg = *ocfg;
	o->emit = emit;
	o->ctx = ctx;
	for (int s = 0; s < CLS_NUM_SENSORS; s++)
		o->w[s].phase = ORD_DOWN;
	return 0;
}

static void out_init(struct ord_out *out, enum ord_out_type type,
		     enum cls_sensor s, uint32_t gen)
{
	memset(out, 0, sizeof(*out));
	out->type = type;
	out->sensor = s;
	out->gen = gen;
}

/* Feed order for worker readings: (t, sensor, gen, seq). */
static int entry_before(const struct ord_entry *a, const struct ord_entry *b)
{
	if (a->t != b->t)
		return a->t < b->t;
	if (a->sensor != b->sensor)
		return a->sensor < b->sensor;
	if (a->gen != b->gen)
		return a->gen < b->gen;
	return a->seq < b->seq;
}

/* Insert keeping q sorted. The caller has made room (qlen < CAP). */
static void q_insert(struct ord *o, const struct ord_entry *e)
{
	unsigned i = o->qlen;

	while (i > 0 && entry_before(e, &o->q[i - 1]))
		i--;
	memmove(&o->q[i + 1], &o->q[i], (o->qlen - i) * sizeof(o->q[0]));
	o->q[i] = *e;
	o->qlen++;
}

static void q_remove(struct ord *o, unsigned i)
{
	memmove(&o->q[i], &o->q[i + 1], (o->qlen - i - 1) * sizeof(o->q[0]));
	o->qlen--;
}

static void report_discard(struct ord *o, enum cls_sensor s, uint32_t gen,
			   uint32_t seq, uint8_t msg_type, uint64_t t,
			   enum ord_reason reason)
{
	struct ord_out out;

	out_init(&out, ORD_OUT_DISCARDED, s, gen);
	out.u.discarded.seq = seq;
	out.u.discarded.msg_type = msg_type;
	out.u.discarded.t_event_ns = t;
	out.u.discarded.reason = reason;
	o->n.discarded++;
	o->emit(o->ctx, &out);
}

/* Discard sensor s's unfed readings: all of them, or only one gen's. */
static void discard_entries(struct ord *o, enum cls_sensor s, int only_gen,
			    uint32_t gen, enum ord_reason reason)
{
	unsigned i = 0;

	while (i < o->qlen) {
		const struct ord_entry e = o->q[i];

		if (e.sensor == s && (!only_gen || e.gen == gen)) {
			q_remove(o, i);
			report_discard(o, s, e.gen, e.seq, DM_READING, e.t,
				       reason);
		} else {
			i++;
		}
	}
}

static void report_episode(struct ord *o, const struct cls_episode *ep)
{
	struct ord_out out;
	uint64_t decision = ep->end_ns;

	if (!(ep->flags & CLS_FLAG_TIMED_OUT))
		decision += o->cls.cfg.quiet_ns;
	o->n.episodes++;
	o->last_decision_ns = decision;
	out_init(&out, ORD_OUT_EPISODE, CLS_BEAM_LO, 0);
	out.u.episode.id = o->n.episodes;
	out.u.episode.decision_ns = decision;
	out.u.episode.ep = *ep;
	o->emit(o->ctx, &out);
}

/*
 * Feed one input. Every caller passes t >= T_c (queued readings and
 * markers are never below T_c), so cls_feed() cannot reject the time.
 */
static void apply(struct ord *o, enum cls_sensor s, enum cls_state state,
		  uint64_t t, enum ord_origin origin, uint32_t gen,
		  uint32_t seq)
{
	struct cls_input in = { .t_ns = t, .sensor = s, .state = state };
	struct cls_episode ep;
	struct ord_out out;

	if (cls_feed(&o->cls, &in, &ep) == 1)
		report_episode(o, &ep);
	o->tc = t;
	o->n.applied++;
	out_init(&out, ORD_OUT_APPLIED, s, gen);
	out.u.applied.t_ns = t;
	out.u.applied.state = state;
	out.u.applied.origin = origin;
	out.u.applied.seq = seq;
	o->emit(o->ctx, &out);
}

/*
 * Feed every queued reading and unknown marker with t < w, in order, then
 * tick the classifier to w. A marker goes after a reading at the same t.
 */
static void feed_until(struct ord *o, uint64_t w)
{
	struct cls_episode ep;

	for (;;) {
		int m = -1;

		for (int s = 0; s < CLS_NUM_SENSORS; s++) {
			if (o->w[s].marker &&
			    (m < 0 || o->w[s].marker_t < o->w[m].marker_t))
				m = s;
		}
		if (o->qlen > 0 && o->q[0].t < w &&
		    (m < 0 || o->q[0].t <= o->w[m].marker_t)) {
			const struct ord_entry e = o->q[0];

			q_remove(o, 0);
			apply(o, e.sensor, e.state, e.t, ORD_ORIGIN_WORKER,
			      e.gen, e.seq);
		} else if (m >= 0 && o->w[m].marker_t < w) {
			o->w[m].marker = 0;
			apply(o, m, CLS_UNKNOWN, o->w[m].marker_t,
			      ORD_ORIGIN_HUB, o->w[m].marker_gen, 0);
		} else {
			break;
		}
	}
	if (w > o->tc) {
		if (cls_tick(&o->cls, w, &ep) == 1)
			report_episode(o, &ep);
		o->tc = w;
	}
}

/* W = min F over workers that are not down. Returns 0 if all are down. */
static int watermark(const struct ord *o, uint64_t *w)
{
	int any = 0;

	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		if (o->w[s].phase == ORD_DOWN)
			continue;
		if (!any || o->w[s].frontier < *w)
			*w = o->w[s].frontier;
		any = 1;
	}
	return any;
}

static void advance(struct ord *o)
{
	uint64_t w;

	if (watermark(o, &w))
		feed_until(o, w);
}

static void report_failed(struct ord *o, enum cls_sensor s,
			  enum ord_reason reason, uint64_t unknown_ns,
			  int kill, int kept)
{
	struct ord_out out;

	o->n.failures++;
	out_init(&out, ORD_OUT_WORKER_FAILED, s, o->w[s].gen);
	out.u.failed.reason = reason;
	out.u.failed.unknown_ns = unknown_ns;
	out.u.failed.kill = kill;
	out.u.failed.readings_kept = kept;
	o->emit(o->ctx, &out);
}

/* Kept failure: received readings stay; unknown from U. */
static void fail_kept(struct ord *o, enum cls_sensor s,
		      enum ord_reason reason, int kill)
{
	struct ord_worker *w = &o->w[s];

	if (w->marker) {
		/* Still unknown from the earlier failure: this instance's
		 * readings all come after that marker, so drop them. */
		discard_entries(o, s, 1, w->gen, ORD_R_SUPERSEDED);
	} else {
		uint64_t u = w->frontier;

		if (w->have_t && w->last_t > u)
			u = w->last_t;
		w->marker = 1;
		w->marker_t = u;
		w->marker_gen = w->gen;
	}
	w->phase = ORD_DOWN;
	report_failed(o, s, reason, w->marker_t, kill, 1);
}

/* Dropped failure: stream not trusted; unfed readings go; unknown at T_c. */
static void fail_dropped(struct ord *o, enum cls_sensor s,
			 enum ord_reason reason)
{
	struct ord_worker *w = &o->w[s];

	discard_entries(o, s, 0, 0, reason);
	w->marker = 1;
	w->marker_t = o->tc;
	w->marker_gen = w->gen;
	w->phase = ORD_DOWN;
	report_failed(o, s, reason, o->tc, 1, 0);
}

static void protocol_error(struct ord *o, enum cls_sensor s,
			   const struct dm_msg *m)
{
	report_discard(o, s, m->gen, m->seq, m->type, m->t_event_ns,
		       ORD_R_PROTOCOL);
	fail_dropped(o, s, ORD_R_PROTOCOL);
}

/* The worker holding W back: lowest frontier, lowest sensor on a tie. */
static int laggard(const struct ord *o)
{
	int lag = -1;

	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		if (o->w[s].phase != ORD_DOWN &&
		    (lag < 0 || o->w[s].frontier < o->w[lag].frontier))
			lag = s;
	}
	return lag;
}

static void on_reading(struct ord *o, enum cls_sensor s,
		       const struct dm_msg *m, uint64_t rx_ns)
{
	struct ord_worker *w = &o->w[s];
	uint64_t t = m->t_event_ns;
	uint64_t promise = w->frontier;
	struct ord_entry e;

	if (m->state > CLS_UNKNOWN || m->kind < DM_INITIAL ||
	    m->kind > DM_RESYNC ||
	    (w->phase == ORD_STARTING) != (m->kind == DM_INITIAL)) {
		protocol_error(o, s, m);
		return;
	}
	w->phase = ORD_LIVE;
	if (m->kind == DM_INITIAL)
		w->last_progress_rx = rx_ns; /* stall clock starts now */

	if (w->have_t && w->last_t > promise)
		promise = w->last_t;
	if (t < promise) {
		struct ord_out out;

		o->n.timing_faults++;
		out_init(&out, ORD_OUT_TIMING_FAULT, s, w->gen);
		out.u.fault.seq = m->seq;
		out.u.fault.t_event_ns = t;
		out.u.fault.promise_ns = promise;
		out.u.fault.cls_ns = o->tc;
		out.u.fault.rx_ns = rx_ns;
		out.u.fault.affects_results = t < o->tc;
		o->emit(o->ctx, &out);
		if (t < o->tc) {
			if (o->n.episodes > 0 && o->last_decision_ns >= t) {
				out_init(&out, ORD_OUT_INVALIDATE, s, w->gen);
				out.u.invalidate.from_ns = t;
				out.u.invalidate.through_id = o->n.episodes;
				out.u.invalidate.cls_ns = o->tc;
				o->n.invalidations++;
				o->emit(o->ctx, &out);
			}
			report_discard(o, s, w->gen, m->seq, DM_READING, t,
				       ORD_R_TIMING);
			fail_dropped(o, s, ORD_R_TIMING);
			return;
		}
		/* t >= T_c: feeding it in order changes no result. */
	}
	if (!w->have_t || t > w->last_t)
		w->last_t = t;
	w->have_t = 1;

	/* Full: drop whoever holds W back until there is room (<= 3 times). */
	while (o->qlen == ORD_QUEUE_CAP && w->phase != ORD_DOWN) {
		o->n.overflows++;
		fail_dropped(o, laggard(o), ORD_R_OVERFLOW);
		advance(o);
	}
	if (w->phase == ORD_DOWN) {
		report_discard(o, s, m->gen, m->seq, DM_READING, t,
			       ORD_R_OVERFLOW);
		return;
	}
	e.t = t;
	e.gen = w->gen;
	e.seq = m->seq;
	e.sensor = (uint8_t)s;
	e.state = m->state;
	q_insert(o, &e);
}

int ord_message(struct ord *o, enum cls_sensor s, const struct dm_msg *m,
		uint64_t rx_ns)
{
	struct ord_worker *w;

	if (!o || !m || (unsigned)s >= CLS_NUM_SENSORS)
		return -1;
	w = &o->w[s];

	/* From an instance that already failed or was replaced. */
	if (w->phase == ORD_DOWN || m->gen != w->gen) {
		report_discard(o, s, m->gen, m->seq, m->type, m->t_event_ns,
			       ORD_R_STALE);
		return 0;
	}
	if (m->version != DM_VERSION || m->sensor != s ||
	    m->seq != w->next_seq || m->safe_ns < w->last_safe ||
	    m->safe_ns > rx_ns ||
	    (m->type == DM_READING && m->t_event_ns > rx_ns) ||
	    (m->type == DM_HELLO) == (w->hello_seen != 0)) {
		protocol_error(o, s, m);
		advance(o);
		return 0;
	}
	w->next_seq++;
	w->hello_seen = 1;
	w->last_safe = m->safe_ns;
	if (m->safe_ns > w->frontier)
		w->frontier = m->safe_ns;

	switch (m->type) {
	case DM_HELLO:
		break;
	case DM_READING:
		on_reading(o, s, m, rx_ns);
		break;
	case DM_PROGRESS:
		if (w->phase != ORD_LIVE)
			protocol_error(o, s, m); /* before INITIAL */
		else
			w->last_progress_rx = rx_ns;
		break;
	case DM_ERROR: {
		struct ord_out out;

		out_init(&out, ORD_OUT_WORKER_ERROR, s, w->gen);
		out.u.error.code = m->kind;
		out.u.error.fatal = m->fatal != 0;
		o->emit(o->ctx, &out);
		if (m->fatal)
			fail_kept(o, s, ORD_R_FATAL_ERROR, 0);
		break;
	}
	case DM_BYE:
		fail_kept(o, s, ORD_R_BYE, 0);
		break;
	default:
		protocol_error(o, s, m);
		break;
	}
	advance(o);
	return 0;
}

int ord_worker_started(struct ord *o, enum cls_sensor s, uint32_t gen,
		       uint64_t t_fork_ns)
{
	struct ord_worker *w;

	if (!o || (unsigned)s >= CLS_NUM_SENSORS)
		return -1;
	w = &o->w[s];
	if (w->phase != ORD_DOWN || gen <= w->gen || t_fork_ns < o->tc)
		return -1;
	/* The unknown marker, if any, survives: it is still to be fed. */
	w->phase = ORD_STARTING;
	w->hello_seen = 0;
	w->have_t = 0;
	w->gen = gen;
	w->next_seq = 0;
	w->frontier = t_fork_ns; /* nothing of gen can be stamped earlier */
	w->last_safe = 0;
	w->last_t = 0;
	w->t_fork = t_fork_ns;
	w->last_progress_rx = t_fork_ns;
	advance(o);
	return 0;
}

int ord_worker_exited(struct ord *o, enum cls_sensor s, uint32_t gen)
{
	if (!o || (unsigned)s >= CLS_NUM_SENSORS)
		return -1;
	if (o->w[s].phase != ORD_DOWN && o->w[s].gen == gen) {
		fail_kept(o, s, ORD_R_EXITED, 0);
		advance(o);
	}
	return 0;
}

int ord_check(struct ord *o, uint64_t now_ns)
{
	uint64_t w;

	if (!o || now_ns < o->tc)
		return -1;
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		const struct ord_worker *wk = &o->w[s];

		if (wk->phase == ORD_STARTING && now_ns >= wk->t_fork &&
		    now_ns - wk->t_fork >= o->cfg.startup_ns)
			fail_kept(o, s, ORD_R_STARTUP_TIMEOUT, 1);
		else if (wk->phase == ORD_LIVE &&
			 now_ns >= wk->last_progress_rx &&
			 now_ns - wk->last_progress_rx >= o->cfg.stall_ns)
			fail_kept(o, s, ORD_R_STALL, 1);
	}
	if (watermark(o, &w))
		feed_until(o, w);
	else
		feed_until(o, now_ns); /* all down: nothing in transit */
	return 0;
}

const char *ord_reason_name(enum ord_reason r)
{
	switch (r) {
	case ORD_R_NONE:            return "none";
	case ORD_R_EXITED:          return "exited";
	case ORD_R_BYE:             return "bye";
	case ORD_R_FATAL_ERROR:     return "fatal-error";
	case ORD_R_STALL:           return "stall";
	case ORD_R_STARTUP_TIMEOUT: return "startup-timeout";
	case ORD_R_PROTOCOL:        return "protocol";
	case ORD_R_TIMING:          return "timing";
	case ORD_R_OVERFLOW:        return "overflow";
	case ORD_R_STALE:           return "stale";
	case ORD_R_SUPERSEDED:      return "superseded";
	}
	return "?";
}
