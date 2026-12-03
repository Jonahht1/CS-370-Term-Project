/*
 * classifier.h - doorway activity classifier (pure logic, no I/O).
 *
 * Turns a stream of sensor state changes into "episodes" of activity and
 * labels each one by size: human-sized, pet-sized, brief, or uncertain.
 * It never touches GPIO, files, clocks, or IPC; the caller passes every
 * timestamp in. That lets the unit tests replay exact synthetic sequences,
 * and lets the future hub feed it events from any source.
 *
 * The two beams are stacked vertically (beam_lo below beam_hi). They say
 * how TALL the activity was, never which DIRECTION it went.
 *
 * Episode rules (proposed by Cole, 2026-12-01; not yet in DESIGN.md as
 * established):
 *   start   a beam goes from clear to blocked while no episode is open.
 *           Door changes never start an episode.
 *   end     both beams have stayed clear for cfg.quiet_ns. Nothing is
 *           labeled until then, so a lower-beam block is never called
 *           pet-sized while an upper-beam block could still arrive.
 *   size    decided once, when the episode ends (see cls_classify()).
 *   door    context only: was the door open during the episode? It does
 *           not change the size label, and an open door does not keep an
 *           episode open, so one long door-open period can hold many
 *           episodes.
 *   timeout if a beam is still blocked cfg.max_episode_ns after the
 *           episode started (someone standing in the doorway, a blocked
 *           or misaligned beam), the episode ends there, flagged
 *           CLS_FLAG_TIMED_OUT and labeled uncertain. Any beam still
 *           blocked is then held (see below).
 *   unknown every sensor starts CLS_UNKNOWN, and the caller sends
 *           CLS_UNKNOWN when a sensor becomes unavailable. A beam that
 *           goes from unknown straight to blocked is held: ignored until
 *           it reads clear, because we never saw when that block began.
 *           An episode during which any beam is unknown or held is
 *           flagged CLS_FLAG_DEGRADED and labeled uncertain; the other
 *           beam can still start episodes, so activity is not lost. An
 *           unknown door only makes the door context unknown.
 *
 * TIMESTAMP ORDERING (caller contract)
 *   - Every t_ns / now_ns is CLOCK_MONOTONIC nanoseconds, the same clock
 *     sensortest logs. Times across cls_feed() and cls_tick() calls,
 *     taken together, must never decrease. Equal times are allowed and
 *     are applied in call order. A call that goes backwards returns -1
 *     and changes nothing.
 *   - Episode end is decided by time, not by call: an episode whose quiet
 *     deadline (last beam clear + quiet_ns) is <= t has ended, and so has
 *     one with a beam still blocked at its timeout deadline. cls_feed()
 *     first finishes such an episode, then applies its event, so an event
 *     at or after the deadline starts fresh, and one even 1 ns earlier is
 *     part of the old episode. cls_tick() is only needed when no events
 *     arrive; calling it early, late, or not at all does not change any
 *     episode's label or times, only when the result is reported.
 *   - cls_tick(now) promises that no event with a time before `now` is
 *     still waiting to be fed. With kernel edge timestamps, events reach
 *     the program after they happen, so do not tick with a clock reading
 *     taken after a wait. Safe pattern: read the clock, THEN poll(); if
 *     poll() times out with nothing ready, tick with that earlier
 *     reading. Any event not yet queued then has a later timestamp.
 *   - Polling-mode timestamps are when a change was observed, not when it
 *     happened; the classifier cannot tell the difference.
 */
#ifndef CLASSIFIER_H
#define CLASSIFIER_H

#include <stdint.h>

enum cls_sensor { CLS_BEAM_LO, CLS_BEAM_HI, CLS_DOOR, CLS_NUM_SENSORS };

enum cls_state {
	CLS_INACTIVE, /* beam clear, door closed */
	CLS_ACTIVE,   /* beam blocked, door open */
	CLS_UNKNOWN,  /* no reading yet, or sensor unavailable */
};

/* One sensor state change. */
struct cls_input {
	uint64_t t_ns;
	enum cls_sensor sensor;
	enum cls_state state;
};

/*
 * Timing thresholds. UNCALIBRATED: the defaults are guesses made before
 * the beams were mounted in a doorway. Tune them from labeled live trials
 * and record the evidence before treating any value as final. Every
 * field must be > 0; cls_init() rejects a zero.
 */
struct cls_config {
	uint64_t quiet_ns;     /* both beams clear this long ends an episode */
	uint64_t min_block_ns; /* shorter blocking counts only as "brief" */
	uint64_t max_episode_ns; /* a beam blocked this long times it out */
};

#define CLS_DEFAULT_QUIET_NS     1000000000ull /* 1000 ms, uncalibrated */
#define CLS_DEFAULT_MIN_BLOCK_NS   30000000ull /*   30 ms, uncalibrated */
#define CLS_DEFAULT_MAX_EPISODE_NS 30000000000ull /* 30 s, uncalibrated */

enum cls_class {
	CLS_HUMAN_SIZED, /* both beams blocked at the same time */
	CLS_PET_SIZED,   /* only the lower beam, and the upper never blocked */
	CLS_BRIEF,       /* too short to classify; NOT assumed to be noise */
	CLS_UNCERTAIN,   /* beams disagree; not enough to say */
};

enum cls_door {
	CLS_DOOR_OPEN,    /* door was open at some point in the episode */
	CLS_DOOR_CLOSED,  /* door was known closed the whole episode */
	CLS_DOOR_UNKNOWN, /* never seen open, and its state was unknown */
};

/* cls_episode.flags bits */
#define CLS_FLAG_TIMED_OUT 0x1u /* ended by max_episode_ns, not by quiet */
#define CLS_FLAG_DEGRADED  0x2u /* a beam was unknown or held during it */

struct cls_episode {
	enum cls_class cls;
	enum cls_door door;
	uint64_t start_ns;  /* first beam blocked */
	uint64_t end_ns;    /* last beam cleared (not the quiet deadline),
			       or start_ns + max_episode_ns on a timeout */
	uint64_t lo_ns;     /* total time beam_lo was blocked */
	uint64_t hi_ns;     /* total time beam_hi was blocked */
	uint64_t both_ns;   /* total time both were blocked together */
	unsigned lo_blocks; /* clear -> blocked changes on beam_lo */
	unsigned hi_blocks; /* clear -> blocked changes on beam_hi */
	unsigned flags;     /* CLS_FLAG_* */
};

/* All fields are private to classifier.c; declared here for sizing. */
struct classifier {
	struct cls_config cfg;
	enum cls_state state[CLS_NUM_SENSORS];
	int held[CLS_NUM_SENSORS]; /* blocked, but ignored until clear */
	uint64_t last_ns;    /* time of the latest feed/tick */
	int open;            /* an episode is in progress */
	uint64_t clear_ns;   /* when both beams last became clear */
	struct cls_episode ep;
	int door_seen_open, door_seen_unknown;
};

/* Fill cfg with the (uncalibrated) defaults. */
void cls_default_config(struct cls_config *cfg);

/*
 * Start with no episode open and every sensor unknown; feed each sensor's
 * initial reading next. Returns 0, or -1 if cfg is invalid: quiet_ns,
 * min_block_ns, and max_episode_ns must all be > 0. On -1, *c is not
 * modified.
 */
int cls_init(struct classifier *c, const struct cls_config *cfg);

/*
 * Apply one state change. Returns 1 if an episode finished (written to
 * *out), 0 if not, or -1 if the input is invalid (time went backwards,
 * bad sensor or state); on -1 nothing changes.
 */
int cls_feed(struct classifier *c, const struct cls_input *in,
	     struct cls_episode *out);

/*
 * Report the open episode if its quiet or timeout deadline is <= now_ns.
 * Same returns as cls_feed().
 */
int cls_tick(struct classifier *c, uint64_t now_ns, struct cls_episode *out);

/* The size rule, applied to a finished episode's totals. */
enum cls_class cls_classify(const struct cls_episode *ep,
			    const struct cls_config *cfg);

const char *cls_class_name(enum cls_class cls);
const char *cls_door_name(enum cls_door door);

#endif /* CLASSIFIER_H */
