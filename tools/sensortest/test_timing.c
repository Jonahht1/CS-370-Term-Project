/*
 * test_timing.c - checks timing.c with hand-written SYNTHETIC sequences.
 * These prove the pairing rules, not any real latency.
 */
#include "timing.h"

#include <stdio.h>

static int fails;

#define CHECK(c) do { \
	if (!(c)) { \
		printf("FAIL line %d: %s\n", __LINE__, #c); \
		fails++; \
	} } while (0)

/* Checks at 0, 100, 200, ... each reading the pin from t to t+4. */
static void fill(struct t_sample *s, const char *levels, size_t n)
{
	for (size_t j = 0; j < n; j++)
		s[j] = (struct t_sample){ j * 100, j * 100 + 4,
					  levels[j] == 'H' };
}

#define EV(t, q, r) { .ref_ns = (t), .seq = (q), .rising = (r) }
#define POLLED(levels) \
	(fill(s, levels, sizeof(levels) - 1), \
	 t_classify_polled(ev, sizeof(ev) / sizeof(ev[0]), s, \
			   sizeof(levels) - 1))

int main(void)
{
	struct t_sample s[16];

	{	/* block, then clear */
		struct t_event ev[] = { EV(130, 1, 0), EV(350, 2, 1) };
		CHECK(POLLED("HHLLHH") == 0);
		CHECK(ev[0].status == T_OK && ev[0].noticed_ns == 204);
		CHECK(ev[1].status == T_OK && ev[1].noticed_ns == 404);
	}
	{	/* a pulse between two checks is missed, the next change is not */
		struct t_event ev[] = { EV(110, 1, 0), EV(150, 2, 1),
					EV(250, 3, 0) };
		CHECK(POLLED("HHHL") == 0);
		CHECK(ev[0].status == T_MISSED && ev[1].status == T_MISSED);
		CHECK(ev[2].status == T_OK && ev[2].noticed_ns == 304);
	}
	{	/* three changes, one seen: cannot say which */
		struct t_event ev[] = { EV(110, 1, 0), EV(130, 2, 1),
					EV(150, 3, 0) };
		CHECK(POLLED("HHL") == 0);
		for (int k = 0; k < 3; k++)
			CHECK(ev[k].status == T_AMBIGUOUS && !ev[k].noticed_ns);
	}
	{	/* recorded during a check that did not see it: next check */
		struct t_event ev[] = { EV(102, 1, 0) };
		CHECK(POLLED("HHL") == 0);
		CHECK(ev[0].status == T_OK && ev[0].noticed_ns == 204);
	}
	{	/* recorded during a check that did see it */
		struct t_event ev[] = { EV(102, 1, 0) };
		CHECK(POLLED("HLL") == 0);
		CHECK(ev[0].status == T_OK && ev[0].noticed_ns == 104);
	}
	{	/* polled before Linux recorded it: never a negative latency */
		struct t_event ev[] = { EV(106, 1, 0) };
		CHECK(POLLED("HLL") == 1);
		CHECK(ev[0].status == T_AMBIGUOUS);
	}
	{	/* dropped record */
		struct t_event ev[] = { EV(130, 1, 0), EV(350, 4, 1) };
		uint64_t tmp[2];
		CHECK(POLLED("HHLLH") == 0);
		CHECK(ev[0].status == T_OK && ev[1].status == T_AMBIGUOUS);
		CHECK(t_summarize(ev, 2, tmp).lost == 2);
	}
	{	/* same direction twice: a change in between was not recorded */
		struct t_event ev[] = { EV(130, 1, 0), EV(350, 2, 0) };
		CHECK(POLLED("HHLLL") == 0);
		CHECK(ev[1].status == T_AMBIGUOUS);
	}
	{	/* before the first check and after the last */
		struct t_event ev[] = { EV(2, 1, 0), EV(250, 2, 1) };
		CHECK(POLLED("LLL") == 0);
		CHECK(ev[0].status == T_BOUNDARY && ev[1].status == T_BOUNDARY);
	}
	{	/* edge mode */
		struct t_event ev[] = {
			{ 100, 110, 1, 0, T_OK }, { 200, 210, 2, 1, T_OK },
			{ 300, 310, 3, 1, T_OK }, { 400, 410, 5, 0, T_OK },
			{ 500, 490, 6, 1, T_OK },
		};
		t_classify_edges(ev, 5);
		CHECK(ev[0].status == T_OK && ev[1].status == T_OK);
		CHECK(ev[2].status == T_AMBIGUOUS); /* repeated direction */
		CHECK(ev[3].status == T_AMBIGUOUS); /* sequence gap */
		CHECK(ev[4].status == T_AMBIGUOUS); /* noticed too early */
	}
	{	/* statistics: latencies 20, 19, ..., 1 */
		struct t_event ev[20];
		uint64_t tmp[20];
		for (unsigned k = 0; k < 20; k++)
			ev[k] = (struct t_event){ 1000, 1020 - k, k + 1,
						  (int)(k % 2), T_OK };
		struct t_summary r = t_summarize(ev, 20, tmp);
		CHECK(r.count[T_OK] == 20 && r.lost == 0);
		CHECK(r.mean_ns == 10.5 && r.median_ns == 10.5);
		CHECK(r.p95_ns == 19 && r.max_ns == 20);
		r = t_summarize(ev, 0, tmp);
		CHECK(r.count[T_OK] == 0 && r.max_ns == 0);
	}

	printf("test_timing (SYNTHETIC): %s\n", fails ? "FAIL" : "ok");
	return fails != 0;
}
