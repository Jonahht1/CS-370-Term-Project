/*
 * order.h - put sensor readings from separate workers into one time order
 * and feed them to the classifier (Mechanism E hub core; pure logic).
 *
 * No GPIO, sockets, processes, clocks, files, or allocation: the hub
 * passes in every message, every worker lifecycle change, and every time,
 * and gets results back through one callback. That keeps the ordering
 * rules unit-testable with exact synthetic sequences. DESIGN.md section 2
 * ("Hub ordering rules") is the policy this file implements.
 *
 * Core rule. F[s] (frontier) is the highest promise received from sensor
 * s's current worker: its latest safe_ns, or the hub's fork time T_fork
 * if higher. W = min F[s] over workers that are not down. A reading is fed
 * to the classifier only once t < W (strict: at t = W another worker may
 * still have a reading in transit), then cls_tick(W) runs. T_c is the
 * last time given to the classifier; it never decreases.
 *
 * Equal times are fed in the order (t, origin, sensor, gen, seq): worker
 * readings before hub-made "unknown" markers, then beam_lo, beam_hi, door.
 *
 * Failures come in two kinds:
 *   kept     exited, BYE, fatal ERROR, stall, startup timeout. Readings
 *            already received are still fed; the sensor becomes unknown
 *            at U = max(F[s], last reading time).
 *   dropped  protocol error, timing fault that affects results, queue
 *            overflow. The worker's stream is not trusted: its unfed
 *            readings are discarded and the sensor becomes unknown at T_c.
 * Each sensor holds at most one pending unknown marker. If it fails again
 * before that marker is fed, the newer instance's unfed readings are
 * discarded (SUPERSEDED) and the earlier marker stands. Its state comes
 * back only from a restarted worker's INITIAL reading; nothing here ever
 * invents one.
 *
 * Timing faults. A reading is late if t_event < F[s] or < the previous
 * reading time from the same worker. Its timestamp is never changed.
 *   t_event >= T_c  nothing at or after it was fed yet: it is fed in
 *                   order, results are unaffected, the fault is reported.
 *   t_event <  T_c  it cannot be fed. Reported, the worker is dropped
 *                   (sensor unknown at T_c, so the open episode becomes
 *                   uncertain), and if any reported episode's decision
 *                   time is >= t_event an INVALIDATE is emitted.
 * Decision time is when the classifier could decide an episode: end_ns +
 * quiet_ns, or end_ns for a timeout. It never decreases from one episode
 * to the next, so "decision >= from_ns, id <= through_id" names every
 * affected episode with O(1) memory.
 */
#ifndef ORDER_H
#define ORDER_H

#include <stdint.h>

#include "classifier.h"
#include "msg.h"

#define ORD_QUEUE_CAP 256 /* worker readings waiting for W */

struct ord_config {
	uint64_t stall_ns;   /* LIVE worker with no PROGRESS this long fails */
	uint64_t startup_ns; /* no HELLO + INITIAL this long after fork fails */
};

#define ORD_DEFAULT_STALL_NS   3000000000ull /* 3 s, a target to tune */
#define ORD_DEFAULT_STARTUP_NS 3000000000ull /* 3 s, a target to tune */

enum ord_origin { ORD_ORIGIN_WORKER, ORD_ORIGIN_HUB };

enum ord_reason {
	ORD_R_NONE,
	/* kept failures */
	ORD_R_EXITED,          /* socket EOF or waitpid */
	ORD_R_BYE,             /* orderly exit */
	ORD_R_FATAL_ERROR,     /* worker sent a fatal ERROR */
	ORD_R_STALL,           /* no PROGRESS for stall_ns */
	ORD_R_STARTUP_TIMEOUT, /* no HELLO + INITIAL within startup_ns */
	/* dropped failures */
	ORD_R_PROTOCOL,        /* bad version/sensor/seq/order/time */
	ORD_R_TIMING,          /* late reading after T_c moved past it */
	ORD_R_OVERFLOW,        /* held W back while the queue was full */
	/* discard-only reasons */
	ORD_R_STALE,           /* message from an instance no longer current */
	ORD_R_SUPERSEDED,      /* earlier unknown marker still pending */
};

enum ord_out_type {
	ORD_OUT_APPLIED,       /* one input fed to the classifier */
	ORD_OUT_EPISODE,       /* classifier finished an episode */
	ORD_OUT_TIMING_FAULT,  /* late reading (original timestamp kept) */
	ORD_OUT_INVALIDATE,    /* earlier reported episodes are invalid */
	ORD_OUT_DISCARDED,     /* a message or reading that was not fed */
	ORD_OUT_WORKER_FAILED, /* hub must reap (and kill if .kill) + restart */
	ORD_OUT_WORKER_ERROR,  /* ERROR message, for the log */
};

struct ord_out {
	enum ord_out_type type;
	enum cls_sensor sensor; /* unused for EPISODE and INVALIDATE */
	uint32_t gen;
	union {
		struct {
			uint64_t t_ns;
			enum cls_state state;
			enum ord_origin origin;
			uint32_t seq; /* worker readings only */
		} applied;
		struct {
			uint64_t id;          /* 1, 2, 3, ... */
			uint64_t decision_ns; /* see top of file */
			struct cls_episode ep;
		} episode;
		struct {
			uint32_t seq;
			uint64_t t_event_ns; /* original, unchanged */
			uint64_t promise_ns; /* max(F[s], previous reading time) */
			uint64_t cls_ns;     /* T_c when it arrived */
			uint64_t rx_ns;
			int affects_results; /* t_event_ns < cls_ns */
		} fault;
		struct {
			/* every reported episode with decision_ns >= from_ns
			 * and id <= through_id is invalid */
			uint64_t from_ns;
			uint64_t through_id;
			uint64_t cls_ns;
		} invalidate;
		struct {
			uint32_t seq;
			uint8_t msg_type;    /* enum dm_type */
			uint64_t t_event_ns; /* readings: original time */
			enum ord_reason reason;
		} discarded;
		struct {
			enum ord_reason reason;
			uint64_t unknown_ns; /* sensor is unknown from here */
			int kill;            /* process may still be running */
			int readings_kept;   /* kept failure, not dropped */
		} failed;
		struct {
			uint8_t code;
			int fatal;
		} error;
	} u;
};

typedef void (*ord_emit_fn)(void *ctx, const struct ord_out *out);

/* All fields are private to order.c; declared here for sizing. */
enum ord_phase { ORD_DOWN, ORD_STARTING, ORD_LIVE };

struct ord_entry {
	uint64_t t;
	uint32_t gen, seq;
	uint8_t sensor, state;
};

struct ord_worker {
	enum ord_phase phase;
	int hello_seen, have_t;
	uint32_t gen, next_seq;
	uint64_t frontier;   /* F[s] */
	uint64_t last_safe;  /* highest safe_ns received (for monotonicity) */
	uint64_t last_t;     /* latest reading time from this instance */
	uint64_t t_fork;
	uint64_t last_progress_rx;
	int marker;          /* an unknown marker is waiting to be fed */
	uint64_t marker_t;
	uint32_t marker_gen;
};

struct ord_counts {
	uint64_t applied, episodes, timing_faults, invalidations;
	uint64_t discarded, failures, overflows;
};

struct ord {
	struct classifier cls;
	struct ord_config cfg;
	ord_emit_fn emit;
	void *ctx;
	struct ord_worker w[CLS_NUM_SENSORS];
	struct ord_entry q[ORD_QUEUE_CAP]; /* sorted by feed order */
	unsigned qlen;
	uint64_t tc;               /* T_c */
	uint64_t last_decision_ns; /* of the last reported episode */
	struct ord_counts n;
};

void ord_default_config(struct ord_config *cfg);

/*
 * Start with every worker down and every sensor unknown. Returns 0, or -1
 * if a config is invalid (zero timeouts, or cls_init() rejects ccfg).
 */
int ord_init(struct ord *o, const struct cls_config *ccfg,
	     const struct ord_config *ocfg, ord_emit_fn emit, void *ctx);

/*
 * The hub read t_fork_ns from CLOCK_MONOTONIC and then started worker
 * `gen` for sensor s. Returns -1 (nothing changes) unless s is down, gen
 * is higher than any earlier gen for s, and t_fork_ns >= T_c.
 */
int ord_worker_started(struct ord *o, enum cls_sensor s, uint32_t gen,
		       uint64_t t_fork_ns);

/*
 * One message received on sensor s's socket at hub time rx_ns. Problems
 * in the message itself are handled by policy and reported through emit;
 * -1 means only a caller error (bad s or NULL).
 */
int ord_message(struct ord *o, enum cls_sensor s, const struct dm_msg *m,
		uint64_t rx_ns);

/* Worker gen of sensor s exited (socket EOF or waitpid). Returns 0. */
int ord_worker_exited(struct ord *o, enum cls_sensor s, uint32_t gen);

/*
 * Call after every socket has been drained, with a fresh clock reading.
 * Applies the stall and startup timeouts, and when every worker is down
 * advances W to now_ns (nothing can be in transit). Returns -1 if now_ns
 * is before T_c, else 0.
 */
int ord_check(struct ord *o, uint64_t now_ns);

const char *ord_reason_name(enum ord_reason r);

#endif /* ORDER_H */
