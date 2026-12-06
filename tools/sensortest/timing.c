/* timing.c - see timing.h. */
#include "timing.h"

#include <stdlib.h>

/*
 * True if a change is missing from Linux's record just before ev[i]: a gap
 * in the sequence numbers, or two changes in a row in the same direction.
 */
static int record_broken(const struct t_event *ev, size_t i)
{
	if (i == 0)
		return ev[0].seq != 1;
	return ev[i].seq != ev[i - 1].seq + 1 ||
	       ev[i].rising == ev[i - 1].rising;
}

void t_classify_edges(struct t_event *ev, size_t n)
{
	for (size_t i = 0; i < n; i++)
		ev[i].status = record_broken(ev, i) ||
			       ev[i].noticed_ns < ev[i].ref_ns ?
			       T_AMBIGUOUS : T_OK;
}

/*
 * Walk the checks in order. The changes recorded since the previous check
 * are a group, and the group is judged against what this check read:
 *
 *   one change, and the level changed to match it      -> T_OK
 *   an even number, and the level is back where it was -> T_MISSED
 *   anything else, or a broken record                  -> T_AMBIGUOUS
 *
 * A change recorded while a check was in progress (between start_ns and
 * end_ns) that the check did not see belongs to the next check instead.
 */
size_t t_classify_polled(struct t_event *ev, size_t n,
			 const struct t_sample *s, size_t ns)
{
	size_t unreferenced = 0;
	size_t i = 0;

	for (size_t k = 0; k < n; k++) {
		ev[k].noticed_ns = 0;
		ev[k].status = T_BOUNDARY;
	}
	if (ns == 0)
		return 0;

	while (i < n && ev[i].ref_ns <= s[0].end_ns)
		i++; /* before the first check */

	for (size_t j = 1; j < ns; j++) {
		size_t first = i;
		int changed = s[j].high != s[j - 1].high;
		int broken = 0;
		enum t_status st = T_AMBIGUOUS;

		while (i < n && ev[i].ref_ns <= s[j].end_ns)
			i++;
		while (i > first && ev[i - 1].ref_ns > s[j].start_ns &&
		       ev[i - 1].rising != s[j].high)
			i--; /* too late for this check: leave for the next */

		if (i == first) {
			if (changed)
				unreferenced++;
			continue;
		}
		for (size_t k = first; k < i; k++)
			broken |= record_broken(ev, k);
		if (!broken && ev[i - 1].rising == s[j].high) {
			if (i - first == 1 && changed)
				st = T_OK;
			else if ((i - first) % 2 == 0 && !changed)
				st = T_MISSED;
		}
		for (size_t k = first; k < i; k++) {
			ev[k].status = st;
			if (st == T_OK)
				ev[k].noticed_ns = s[j].end_ns;
		}
	}
	return unreferenced;
}

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a;
	uint64_t y = *(const uint64_t *)b;

	return (x > y) - (x < y);
}

struct t_summary t_summarize(const struct t_event *ev, size_t n,
			     uint64_t *scratch)
{
	struct t_summary sum = { 0 };
	unsigned long prev_seq = 0;
	size_t m = 0;
	double total = 0;

	for (size_t i = 0; i < n; i++) {
		sum.count[ev[i].status]++;
		sum.lost += ev[i].seq - prev_seq - 1;
		prev_seq = ev[i].seq;
		if (ev[i].status == T_OK) {
			scratch[m] = ev[i].noticed_ns - ev[i].ref_ns;
			total += (double)scratch[m];
			m++;
		}
	}
	if (m == 0)
		return sum;
	qsort(scratch, m, sizeof(scratch[0]), cmp_u64);
	sum.mean_ns = total / (double)m;
	sum.median_ns = ((double)scratch[(m - 1) / 2] +
			 (double)scratch[m / 2]) / 2.0;
	sum.p95_ns = scratch[(m * 95 + 99) / 100 - 1];
	sum.max_ns = scratch[m - 1];
	return sum;
}

const char *t_status_name(enum t_status st)
{
	switch (st) {
	case T_OK:        return "ok";
	case T_MISSED:    return "missed";
	case T_AMBIGUOUS: return "ambiguous";
	case T_BOUNDARY:  return "boundary";
	default:          return "?";
	}
}
