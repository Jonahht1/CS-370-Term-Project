/*
 * classifier.c - doorway activity classifier. See classifier.h for the
 * episode rules and the timestamp contract callers must follow.
 */
#include "classifier.h"

#include <string.h>

void cls_default_config(struct cls_config *cfg)
{
	cfg->quiet_ns = CLS_DEFAULT_QUIET_NS;
	cfg->min_block_ns = CLS_DEFAULT_MIN_BLOCK_NS;
}

int cls_init(struct classifier *c, const struct cls_config *cfg)
{
	if (cfg->quiet_ns == 0)
		return -1;
	memset(c, 0, sizeof(*c));
	c->cfg = *cfg;
	c->state[CLS_BEAM_LO] = CLS_INACTIVE;
	c->state[CLS_BEAM_HI] = CLS_INACTIVE;
	c->state[CLS_DOOR] = CLS_UNKNOWN;
	return 0;
}

static int blocked(const struct classifier *c, enum cls_sensor s)
{
	return c->state[s] == CLS_ACTIVE;
}

static int both_clear(const struct classifier *c)
{
	return !blocked(c, CLS_BEAM_LO) && !blocked(c, CLS_BEAM_HI);
}

/* Remember the door's current state as context for the open episode. */
static void note_door(struct classifier *c)
{
	if (c->state[CLS_DOOR] == CLS_ACTIVE)
		c->door_seen_open = 1;
	else if (c->state[CLS_DOOR] == CLS_UNKNOWN)
		c->door_seen_unknown = 1;
}

/*
 * Add the time from the previous call up to t to the open episode's
 * blocked totals. States are constant in between, since every change
 * comes through cls_feed().
 */
static void accumulate(struct classifier *c, uint64_t t)
{
	uint64_t dt = t - c->last_ns;
	int lo = blocked(c, CLS_BEAM_LO);
	int hi = blocked(c, CLS_BEAM_HI);

	if (!c->open)
		return;
	if (lo)
		c->ep.lo_ns += dt;
	if (hi)
		c->ep.hi_ns += dt;
	if (lo && hi)
		c->ep.both_ns += dt;
}

/*
 * If the open episode's quiet deadline is <= t, label it, copy it to *out,
 * and close it. Clear for exactly quiet_ns counts as quiet. Returns 1 if
 * an episode finished, else 0.
 */
static int finish_if_quiet(struct classifier *c, uint64_t t,
			   struct cls_episode *out)
{
	if (!c->open || !both_clear(c) || t - c->clear_ns < c->cfg.quiet_ns)
		return 0;
	c->ep.end_ns = c->clear_ns;
	c->ep.cls = cls_classify(&c->ep, &c->cfg);
	if (c->door_seen_open)
		c->ep.door = CLS_DOOR_OPEN;
	else if (c->door_seen_unknown)
		c->ep.door = CLS_DOOR_UNKNOWN;
	else
		c->ep.door = CLS_DOOR_CLOSED;
	*out = c->ep;
	c->open = 0;
	return 1;
}

int cls_feed(struct classifier *c, const struct cls_input *in,
	     struct cls_episode *out)
{
	enum cls_sensor s = in->sensor;
	enum cls_state prev;
	int done;

	if ((unsigned)s >= CLS_NUM_SENSORS || (unsigned)in->state > CLS_UNKNOWN ||
	    in->t_ns < c->last_ns)
		return -1;
	/* Unavailable beams are not handled yet. */
	if (s != CLS_DOOR && in->state == CLS_UNKNOWN)
		return -1;

	/* Time first: finish an expired episode before applying the event. */
	accumulate(c, in->t_ns);
	done = finish_if_quiet(c, in->t_ns, out);
	c->last_ns = in->t_ns;

	prev = c->state[s];
	c->state[s] = in->state;

	if (s == CLS_DOOR) {
		if (c->open)
			note_door(c);
		return done;
	}
	if (in->state == CLS_ACTIVE && prev != CLS_ACTIVE) {
		if (!c->open) {
			memset(&c->ep, 0, sizeof(c->ep));
			c->ep.start_ns = in->t_ns;
			c->open = 1;
			c->door_seen_open = 0;
			c->door_seen_unknown = 0;
			note_door(c);
		}
		if (s == CLS_BEAM_LO)
			c->ep.lo_blocks++;
		else
			c->ep.hi_blocks++;
	} else if (prev == CLS_ACTIVE && both_clear(c)) {
		c->clear_ns = in->t_ns; /* quiet window starts now */
	}
	return done;
}

int cls_tick(struct classifier *c, uint64_t now_ns, struct cls_episode *out)
{
	int done;

	if (now_ns < c->last_ns)
		return -1;
	accumulate(c, now_ns);
	done = finish_if_quiet(c, now_ns, out);
	c->last_ns = now_ns;
	return done;
}

/*
 * Size rule (proposed, thresholds uncalibrated):
 *   both beams blocked together >= min_block       -> human-sized
 *   lower >= min_block, upper never blocked at all -> pet-sized
 *   neither beam blocked >= min_block              -> brief
 *   anything else                                  -> uncertain
 * "Anything else" includes upper beam only, both beams blocked but never
 * together long enough, and a long lower block with a brief upper block.
 * A brief upper block is not dismissed as noise: it could be a human
 * passing at the edge of the beam, so the episode is not called pet-sized.
 */
enum cls_class cls_classify(const struct cls_episode *ep,
			    const struct cls_config *cfg)
{
	uint64_t min = cfg->min_block_ns;

	if (ep->both_ns >= min)
		return CLS_HUMAN_SIZED;
	if (ep->lo_ns >= min && ep->hi_blocks == 0)
		return CLS_PET_SIZED;
	if (ep->lo_ns < min && ep->hi_ns < min)
		return CLS_BRIEF;
	return CLS_UNCERTAIN;
}

const char *cls_class_name(enum cls_class cls)
{
	switch (cls) {
	case CLS_HUMAN_SIZED: return "human-sized";
	case CLS_PET_SIZED:   return "pet-sized";
	case CLS_BRIEF:       return "brief";
	case CLS_UNCERTAIN:   return "uncertain";
	}
	return "?";
}

const char *cls_door_name(enum cls_door door)
{
	switch (door) {
	case CLS_DOOR_OPEN:    return "open";
	case CLS_DOOR_CLOSED:  return "closed";
	case CLS_DOOR_UNKNOWN: return "unknown";
	}
	return "?";
}
