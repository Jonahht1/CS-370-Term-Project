/*
 * test_classifier.c - unit tests for the doorway activity classifier.
 *
 * SYNTHETIC DATA: every sensor sequence in this file is hand-written to
 * exercise one rule. None of it was recorded from the real sensors, and
 * passing these tests says nothing about accuracy in a real doorway.
 * Times are written in milliseconds (MS()) on the same monotonic scale the
 * classifier expects. Thresholds are the uncalibrated defaults (quiet
 * 1000 ms, min block 30 ms) unless a test sets its own.
 *
 * Exit status is 0 only if every check passes.
 */
#include "classifier.h"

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

static struct classifier c;
static struct cls_episode ep; /* last episode reported */

static void setup_with(uint64_t quiet_ns, uint64_t min_block_ns)
{
	struct cls_config cfg = { .quiet_ns = quiet_ns,
				  .min_block_ns = min_block_ns };

	memset(&ep, 0, sizeof(ep));
	CHECK(cls_init(&c, &cfg) == 0);
}

static void setup(void)
{
	setup_with(CLS_DEFAULT_QUIET_NS, CLS_DEFAULT_MIN_BLOCK_NS);
}

static int feed(uint64_t t_ns, enum cls_sensor s, enum cls_state st)
{
	struct cls_input in = { .t_ns = t_ns, .sensor = s, .state = st };

	return cls_feed(&c, &in, &ep);
}

static int tick(uint64_t now_ns)
{
	return cls_tick(&c, now_ns, &ep);
}

/* SYNTHETIC: lower beam only, door open -> pet-sized, but only at QUIET. */
static void test_pet_waits_for_quiet(void)
{
	setup();
	CHECK(feed(MS(500), DOOR, OPENED) == 0);
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1400), LO, CLEAR) == 0);
	CHECK(tick(MS(2000)) == 0);
	CHECK(tick(MS(2400) - 1) == 0); /* 1 ns before the quiet deadline */
	CHECK(tick(MS(2400)) == 1);     /* exactly at the deadline */
	CHECK(ep.cls == CLS_PET_SIZED);
	CHECK(ep.door == CLS_DOOR_OPEN);
	CHECK(ep.start_ns == MS(1000));
	CHECK(ep.end_ns == MS(1400));
	CHECK(ep.lo_ns == MS(400) && ep.hi_ns == 0 && ep.both_ns == 0);
	CHECK(tick(MS(5000)) == 0); /* reported once only */
}

/* SYNTHETIC: lower then upper, overlapping 450 ms -> human-sized. */
static void test_human_overlap(void)
{
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1050), HI, BLOCKED) == 0);
	CHECK(feed(MS(1500), LO, CLEAR) == 0);
	CHECK(feed(MS(1550), HI, CLEAR) == 0);
	CHECK(tick(MS(2550)) == 1);
	CHECK(ep.cls == CLS_HUMAN_SIZED);
	CHECK(ep.both_ns == MS(450));
	CHECK(ep.lo_ns == MS(500) && ep.hi_ns == MS(500));
	CHECK(ep.start_ns == MS(1000) && ep.end_ns == MS(1550));
	CHECK(ep.lo_blocks == 1 && ep.hi_blocks == 1);
}

/*
 * SYNTHETIC: lower beam clears, then the upper beam blocks inside the quiet
 * window. Must not be reported as pet-sized in between; the beams never
 * overlap, so the result is uncertain.
 */
static void test_late_upper_no_early_pet(void)
{
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1300), LO, CLEAR) == 0);
	CHECK(tick(MS(2000)) == 0);              /* no pet call yet */
	CHECK(feed(MS(2200), HI, BLOCKED) == 0); /* 900 ms after lo cleared */
	CHECK(feed(MS(2400), HI, CLEAR) == 0);
	CHECK(tick(MS(3399)) == 0);
	CHECK(tick(MS(3400)) == 1);
	CHECK(ep.cls == CLS_UNCERTAIN);
	CHECK(ep.lo_blocks == 1 && ep.hi_blocks == 1 && ep.both_ns == 0);
	CHECK(ep.start_ns == MS(1000) && ep.end_ns == MS(2400));
}

/* SYNTHETIC: upper beam only -> uncertain. */
static void test_upper_only(void)
{
	setup();
	CHECK(feed(MS(1000), HI, BLOCKED) == 0);
	CHECK(feed(MS(1200), HI, CLEAR) == 0);
	CHECK(tick(MS(2200)) == 1);
	CHECK(ep.cls == CLS_UNCERTAIN);
}

/* SYNTHETIC: short blocks are labeled brief, not dropped as noise. */
static void test_brief(void)
{
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1005), LO, CLEAR) == 0); /* 5 ms < 30 ms */
	CHECK(tick(MS(2005)) == 1);
	CHECK(ep.cls == CLS_BRIEF);
	CHECK(ep.lo_ns == MS(5));

	/* Both beams, together for only 10 ms: still brief. */
	CHECK(feed(MS(3000), LO, BLOCKED) == 0);
	CHECK(feed(MS(3000), HI, BLOCKED) == 0);
	CHECK(feed(MS(3010), LO, CLEAR) == 0);
	CHECK(feed(MS(3010), HI, CLEAR) == 0);
	CHECK(tick(MS(4010)) == 1);
	CHECK(ep.cls == CLS_BRIEF);
	CHECK(ep.both_ns == MS(10));
}

/*
 * SYNTHETIC: a long lower block with a brief upper block is NOT pet-sized,
 * because the upper beam did block. Uncertain instead.
 */
static void test_brief_upper_blocks_pet_call(void)
{
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1100), HI, BLOCKED) == 0);
	CHECK(feed(MS(1110), HI, CLEAR) == 0); /* 10 ms on the upper beam */
	CHECK(feed(MS(1400), LO, CLEAR) == 0);
	CHECK(tick(MS(2400)) == 1);
	CHECK(ep.cls == CLS_UNCERTAIN);
	CHECK(ep.both_ns == MS(10));
}

/* SYNTHETIC: both beams blocked, but one after the other -> uncertain. */
static void test_both_without_overlap(void)
{
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1200), LO, CLEAR) == 0);
	CHECK(feed(MS(1200), HI, BLOCKED) == 0); /* same instant: no overlap */
	CHECK(feed(MS(1400), HI, CLEAR) == 0);
	CHECK(tick(MS(2400)) == 1);
	CHECK(ep.cls == CLS_UNCERTAIN);
	CHECK(ep.both_ns == 0);
}

/* SYNTHETIC: two separate episodes while the door stays open. */
static void test_two_episodes_door_open(void)
{
	setup();
	CHECK(feed(MS(500), DOOR, OPENED) == 0);
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1000), HI, BLOCKED) == 0);
	CHECK(feed(MS(1500), LO, CLEAR) == 0);
	CHECK(feed(MS(1500), HI, CLEAR) == 0);
	/* No tick: the next block finishes the first episode by itself. */
	CHECK(feed(MS(4000), LO, BLOCKED) == 1);
	CHECK(ep.cls == CLS_HUMAN_SIZED && ep.door == CLS_DOOR_OPEN);
	CHECK(ep.end_ns == MS(1500));
	CHECK(feed(MS(4300), LO, CLEAR) == 0);
	CHECK(tick(MS(5300)) == 1);
	CHECK(ep.cls == CLS_PET_SIZED && ep.door == CLS_DOOR_OPEN);
	CHECK(ep.start_ns == MS(4000));
}

/* SYNTHETIC: door context: closed throughout, unknown, opened mid-way. */
static void test_door_context(void)
{
	/* Opened and closed before the episode: closed throughout. */
	setup();
	CHECK(feed(MS(100), DOOR, OPENED) == 0);
	CHECK(feed(MS(200), DOOR, CLOSED) == 0);
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1300), LO, CLEAR) == 0);
	CHECK(tick(MS(2300)) == 1);
	CHECK(ep.door == CLS_DOOR_CLOSED);
	CHECK(ep.cls == CLS_PET_SIZED); /* door does not change the size */

	/* Door never reported. */
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1300), LO, CLEAR) == 0);
	CHECK(tick(MS(2300)) == 1);
	CHECK(ep.door == CLS_DOOR_UNKNOWN);

	/* Door opens during the episode, and closes again before it ends. */
	setup();
	CHECK(feed(MS(100), DOOR, CLOSED) == 0);
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1100), DOOR, OPENED) == 0);
	CHECK(feed(MS(1200), DOOR, CLOSED) == 0);
	CHECK(feed(MS(1300), LO, CLEAR) == 0);
	CHECK(tick(MS(2300)) == 1);
	CHECK(ep.door == CLS_DOOR_OPEN);
}

/*
 * SYNTHETIC: events near the quiet deadline. The lower beam clears at
 * 1400 ms, so the deadline is exactly 2400 ms.
 */
static void test_deadline_boundaries(void)
{
	/* 1 ns before the deadline: same episode, which becomes human. */
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1400), LO, CLEAR) == 0);
	CHECK(feed(MS(2400) - 1, LO, BLOCKED) == 0);
	CHECK(feed(MS(2400) - 1, HI, BLOCKED) == 0);
	CHECK(feed(MS(2600), LO, CLEAR) == 0);
	CHECK(feed(MS(2600), HI, CLEAR) == 0);
	CHECK(tick(MS(3600)) == 1);
	CHECK(ep.cls == CLS_HUMAN_SIZED);
	CHECK(ep.start_ns == MS(1000) && ep.lo_blocks == 2);

	/*
	 * Exactly at the deadline, with no tick first: the event finishes
	 * the old episode (pet) and then starts a new one (human).
	 */
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1400), LO, CLEAR) == 0);
	CHECK(feed(MS(2400), LO, BLOCKED) == 1);
	CHECK(ep.cls == CLS_PET_SIZED);
	CHECK(ep.start_ns == MS(1000) && ep.end_ns == MS(1400));
	CHECK(ep.lo_ns == MS(400));
	CHECK(feed(MS(2400), HI, BLOCKED) == 0);
	CHECK(feed(MS(2600), LO, CLEAR) == 0);
	CHECK(feed(MS(2600), HI, CLEAR) == 0);
	CHECK(tick(MS(3600)) == 1);
	CHECK(ep.cls == CLS_HUMAN_SIZED);
	CHECK(ep.start_ns == MS(2400) && ep.lo_blocks == 1);
	CHECK(ep.lo_ns == MS(200)); /* nothing carried over */

	/* Long after the deadline, still no tick: same split. */
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1400), LO, CLEAR) == 0);
	CHECK(feed(MS(60000), HI, BLOCKED) == 1);
	CHECK(ep.cls == CLS_PET_SIZED && ep.end_ns == MS(1400));
	CHECK(feed(MS(60100), HI, CLEAR) == 0);
	CHECK(tick(MS(61100)) == 1);
	CHECK(ep.cls == CLS_UNCERTAIN && ep.start_ns == MS(60000));

	/* A door event after the deadline finishes the episode too. */
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1400), LO, CLEAR) == 0);
	CHECK(feed(MS(2400), DOOR, OPENED) == 1);
	CHECK(ep.cls == CLS_PET_SIZED && ep.door == CLS_DOOR_UNKNOWN);
	CHECK(tick(MS(9000)) == 0); /* the door alone starts nothing */
}

/* SYNTHETIC: how often cls_tick runs must not change the result. */
static void test_tick_rate_does_not_matter(void)
{
	struct cls_episode a, b;
	uint64_t t;

	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1200), HI, BLOCKED) == 0);
	CHECK(feed(MS(1300), HI, CLEAR) == 0);
	CHECK(feed(MS(1700), LO, CLEAR) == 0);
	CHECK(tick(MS(9000)) == 1);
	a = ep;

	setup();
	for (t = MS(0); t < MS(1000); t += MS(7))
		CHECK(tick(t) == 0);
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(tick(MS(1100)) == 0);
	CHECK(feed(MS(1200), HI, BLOCKED) == 0);
	CHECK(tick(MS(1250)) == 0);
	CHECK(feed(MS(1300), HI, CLEAR) == 0);
	for (t = MS(1301); t < MS(1700); t += MS(13))
		CHECK(tick(t) == 0);
	CHECK(feed(MS(1700), LO, CLEAR) == 0);
	for (t = MS(1700); t < MS(2700); t += MS(10))
		CHECK(tick(t) == 0);
	CHECK(tick(MS(2700)) == 1);
	b = ep;

	CHECK(a.cls == CLS_HUMAN_SIZED && b.cls == a.cls);
	CHECK(b.start_ns == a.start_ns && b.end_ns == a.end_ns);
	CHECK(b.lo_ns == a.lo_ns && b.hi_ns == a.hi_ns);
	CHECK(b.both_ns == a.both_ns);
}

/* SYNTHETIC: time going backwards, and malformed input, are rejected. */
static void test_rejects_bad_input(void)
{
	struct cls_input in = { .t_ns = MS(3000), .sensor = LO,
				.state = BLOCKED };

	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(999), LO, CLEAR) == -1);
	CHECK(tick(MS(999)) == -1);
	CHECK(feed(MS(1000), LO, BLOCKED) == 0); /* equal time is fine */
	CHECK(tick(MS(1500)) == 0);
	CHECK(feed(MS(1400), LO, CLEAR) == -1);  /* earlier than the tick */

	in.sensor = (enum cls_sensor)CLS_NUM_SENSORS;
	CHECK(cls_feed(&c, &in, &ep) == -1);
	in.sensor = LO;
	in.state = (enum cls_state)(CLS_UNKNOWN + 1);
	CHECK(cls_feed(&c, &in, &ep) == -1);

	/* None of the rejected calls changed anything. */
	CHECK(feed(MS(1600), LO, CLEAR) == 0);
	CHECK(tick(MS(2600)) == 1);
	CHECK(ep.cls == CLS_PET_SIZED);
	CHECK(ep.lo_ns == MS(600) && ep.lo_blocks == 1);
}

/* SYNTHETIC: thresholds come from the config, not constants in the code. */
static void test_config(void)
{
	struct cls_config cfg;

	cls_default_config(&cfg);
	CHECK(cfg.quiet_ns == CLS_DEFAULT_QUIET_NS);
	CHECK(cfg.min_block_ns == CLS_DEFAULT_MIN_BLOCK_NS);
	cfg.quiet_ns = 0;
	CHECK(cls_init(&c, &cfg) == -1);

	/* quiet 200 ms, min block 100 ms */
	setup_with(MS(200), MS(100));
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1050), LO, CLEAR) == 0); /* 50 ms: brief here */
	CHECK(tick(MS(1250)) == 1);
	CHECK(ep.cls == CLS_BRIEF);
}

/* SYNTHETIC: repeating the current state is harmless. */
static void test_repeated_state(void)
{
	setup();
	CHECK(feed(MS(1000), LO, BLOCKED) == 0);
	CHECK(feed(MS(1100), LO, BLOCKED) == 0);
	CHECK(feed(MS(1300), LO, CLEAR) == 0);
	CHECK(feed(MS(1350), LO, CLEAR) == 0); /* must not restart quiet */
	CHECK(tick(MS(2300)) == 1);
	CHECK(ep.cls == CLS_PET_SIZED && ep.lo_blocks == 1);
	CHECK(ep.lo_ns == MS(300) && ep.end_ns == MS(1300));
}

struct test {
	const char *name;
	void (*fn)(void);
};

static const struct test tests[] = {
	{ "pet waits for quiet window", test_pet_waits_for_quiet },
	{ "human: beams overlap", test_human_overlap },
	{ "late upper block: no early pet", test_late_upper_no_early_pet },
	{ "upper beam only", test_upper_only },
	{ "brief blocks labeled brief", test_brief },
	{ "brief upper prevents pet call", test_brief_upper_blocks_pet_call },
	{ "both beams, no overlap", test_both_without_overlap },
	{ "two episodes, door open", test_two_episodes_door_open },
	{ "door context", test_door_context },
	{ "quiet deadline boundaries", test_deadline_boundaries },
	{ "tick rate does not matter", test_tick_rate_does_not_matter },
	{ "rejects bad input", test_rejects_bad_input },
	{ "configurable thresholds", test_config },
	{ "repeated state", test_repeated_state },
};

int main(void)
{
	printf("classifier tests (all sensor sequences are SYNTHETIC)\n");
	for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int before = failures;

		tests[i].fn();
		printf("%s  SYNTHETIC  %s\n", failures == before ? "ok  " : "FAIL",
		       tests[i].name);
	}
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
