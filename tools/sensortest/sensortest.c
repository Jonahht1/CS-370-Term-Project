/*
 * sensortest.c - watch all doorway sensors together (libgpiod v2).
 *
 * Grown from tools/beamtest/beamtest.c: same poll loop, signal handling,
 * and cleanup, but one line request now covers every line in the sensor
 * table below, each with the bias and debounce its circuit needs.
 *
 * The two beams will be mounted one above the other (beam_lo under
 * beam_hi; not mounted yet) to tell human-sized from pet-sized activity;
 * they are not used for direction.
 *
 * Every edge is printed with the sensor name and its new state, and the
 * same line is appended to a log file (default events.log, or the path
 * given as the only argument). The log is fsync'd after each batch of
 * events; if opening, writing, or syncing it fails, the program exits
 * with an error rather than keep running without saving events. All
 * lines are inputs; no line is ever configured as an output.
 *
 * Two input modes, for the Mechanism B comparison:
 *   default  edge events: the kernel detects and timestamps each edge,
 *            and poll() sleeps until one arrives.
 *   -p       polling: no edge detection is requested; the levels are
 *            read every -i milliseconds (default 10) and only changes are
 *            logged, tagged "polled". A change that reverts before the
 *            next sample is never seen. A polled timestamp is when the
 *            change was observed, not when it happened; the gap includes
 *            waiting for the next sample plus any scheduling or logging
 *            delay, so it has no fixed bound, and for the door it also
 *            includes software debounce confirmation (see watch_polling).
 *            The log's mode line records which mode and interval produced
 *            each session. This mode alone does not measure detection
 *            latency.
 *
 * Timing test (-t, for C3): measures the delay from Linux recording a
 * beam_lo change to this program noticing it. See the comment above
 * time_edges().
 *
 * Usage: sensortest [-p [-i ms]] [logfile]
 *        sensortest -t [-p [-i ms]] newfile.csv
 * Stop with Ctrl+C (SIGINT) or SIGTERM; all resources are released.
 * `make test` checks the applied line settings and a clean ASan exit.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <gpiod.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "timing.h"

#define CHIP_PATH   "/dev/gpiochip0"  /* pinctrl-rp1 on the Pi 5 */
#define CONSUMER    "sensortest"
#define EVENT_BUF   16                /* edge events read per wakeup */
#define POLL_MS     500               /* max wait before re-checking stop flag */
#define DEFAULT_LOG "events.log"      /* relative to the current directory */
#define LOG_LINE    256               /* max bytes in one formatted line */
#define DEFAULT_POLL_INTERVAL_MS 10   /* -p without -i */
#define MAX_POLL_INTERVAL_MS 10000    /* slower would miss most doorway events */
#define TIMING_SENSOR 0               /* -t measures sensors[0], beam_lo */
#define TIMING_EVENTS 10000           /* -t: most pin changes kept */
#define TIMING_SAMPLES 100000         /* -t -p: most checks kept (16 min at 10 ms) */
#define TIMING_QUEUE 1024             /* -t: kernel event queue size */

struct sensor {
	const char *name;
	unsigned int offset;       /* BCM GPIO number == line offset */
	enum gpiod_line_bias bias;
	unsigned long debounce_us; /* 0 = no debounce */
	const char *high_label;    /* state when the line reads HIGH */
	const char *low_label;     /* state when the line reads LOW */
};

/*
 * Beams (physical pins 11 and 15): the receiver signal comes through an
 * external 100k/100k divider, so an internal pull would shift it; no
 * debounce, since delaying edges would distort when both beams overlap.
 * Door (physical pin 13): the reed switch only shorts the line to ground,
 * so it needs the pull-up; its contacts bounce, so debounce 50 ms.
 */
static const struct sensor sensors[] = {
	/* name      GPIO  bias                      debounce  high     low */
	{ "beam_lo", 17u,  GPIOD_LINE_BIAS_DISABLED, 0,        "clear", "blocked" },
	{ "beam_hi", 22u,  GPIOD_LINE_BIAS_DISABLED, 0,        "clear", "blocked" },
	{ "door",    27u,  GPIOD_LINE_BIAS_PULL_UP,  50000,    "open",  "closed" },
};

#define NUM_SENSORS (sizeof(sensors) / sizeof(sensors[0]))

static volatile sig_atomic_t stop_requested = 0;

static const char *log_path = DEFAULT_LOG;
static int log_fd = -1;

static void on_signal(int signo)
{
	(void)signo;
	stop_requested = 1;
}

/* Return the sensor on this line offset, or NULL if none is. */
static const struct sensor *sensor_by_offset(unsigned int offset)
{
	for (size_t i = 0; i < NUM_SENSORS; i++) {
		if (sensors[i].offset == offset)
			return &sensors[i];
	}
	return NULL;
}

/* Format local wall-clock time, e.g. "2026-10-14 09:30:01.123", into buf. */
static void format_wall_time(char *buf, size_t size)
{
	struct timespec ts;
	struct tm tm;
	char secs[32];

	clock_gettime(CLOCK_REALTIME, &ts);
	localtime_r(&ts.tv_sec, &tm);
	strftime(secs, sizeof(secs), "%Y-%m-%d %H:%M:%S", &tm);
	snprintf(buf, size, "%s.%03ld", secs, ts.tv_nsec / 1000000L);
}

/* Write all len bytes, retrying short writes. Returns 0 or -1 (errno set). */
static int write_all(int fd, const char *buf, size_t len)
{
	while (len > 0) {
		ssize_t n = write(fd, buf, len);

		if (n < 0) {
			if (errno == EINTR)
				continue; /* interrupted before writing: retry */
			return -1;
		}
		buf += n;
		len -= (size_t)n;
	}
	return 0;
}

/*
 * Send one formatted line to the terminal and append it to the log.
 * The line is not on disk until sync_log() runs. Returns 0 or -1.
 */
static int output_line(const char *line, int len)
{
	if (len < 0 || len >= LOG_LINE) {
		fprintf(stderr, "sensortest: log line too long\n");
		return -1;
	}
	fputs(line, stdout);
	fflush(stdout);
	if (write_all(log_fd, line, (size_t)len) < 0) {
		fprintf(stderr, "sensortest: write %s: %s\n", log_path,
			strerror(errno));
		return -1;
	}
	return 0;
}

/* Block until everything written to the log is on disk. Returns 0 or -1. */
static int sync_log(void)
{
	if (fsync(log_fd) < 0) {
		fprintf(stderr, "sensortest: fsync %s: %s\n", log_path,
			strerror(errno));
		return -1;
	}
	return 0;
}

/* Record one sensor-state line. mono_ns is a CLOCK_MONOTONIC timestamp. */
static int record_state(const struct sensor *s, const char *tag,
			uint64_t mono_ns, int high)
{
	char wall[48];
	char line[LOG_LINE];
	int len;

	format_wall_time(wall, sizeof(wall));
	len = snprintf(line, sizeof(line),
		       "%s [mono %llu.%09llu] %-7s (GPIO%u) %-7s %s\n", wall,
		       (unsigned long long)(mono_ns / 1000000000ull),
		       (unsigned long long)(mono_ns % 1000000000ull),
		       s->name, s->offset, tag,
		       high ? s->high_label : s->low_label);
	return output_line(line, len);
}

/* Record a session marker such as "start" or "stop". */
static int record_marker(const char *what)
{
	char wall[48];
	char line[LOG_LINE];
	int len;

	format_wall_time(wall, sizeof(wall));
	len = snprintf(line, sizeof(line), "%s sensortest %s\n", wall, what);
	return output_line(line, len);
}

static uint64_t mono_now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int install_signal_handlers(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0; /* no SA_RESTART: let poll() return EINTR */

	if (sigaction(SIGINT, &sa, NULL) < 0 ||
	    sigaction(SIGTERM, &sa, NULL) < 0) {
		perror("sigaction");
		return -1;
	}
	return 0;
}

/*
 * Add every sensor in the table to line_cfg. One settings object is
 * reused: add_line_settings copies it, so changing the bias afterwards
 * does not affect lines already added. Kernel debounce filters edges, so
 * it is only requested in edge mode; polling debounces in watch_polling.
 * The timing test requests edge detection on its one sensor only.
 */
static int add_sensor_lines(struct gpiod_line_config *line_cfg,
			    struct gpiod_line_settings *settings, int edges,
			    int timing)
{
	for (size_t i = 0; i < NUM_SENSORS; i++) {
		const struct sensor *s = &sensors[i];

		if (gpiod_line_settings_set_bias(settings, s->bias)) {
			perror("gpiod_line_settings_set_bias");
			return -1;
		}
		gpiod_line_settings_set_debounce_period_us(settings,
							   edges ? s->debounce_us : 0);
		if (timing && gpiod_line_settings_set_edge_detection(settings,
				i == TIMING_SENSOR ? GPIOD_LINE_EDGE_BOTH :
						     GPIOD_LINE_EDGE_NONE)) {
			perror("gpiod_line_settings_set_edge_detection");
			return -1;
		}
		if (gpiod_line_config_add_line_settings(line_cfg, &s->offset, 1,
							settings)) {
			perror("gpiod_line_config_add_line_settings");
			return -1;
		}
	}
	return 0;
}

/* Record every pending edge event, then sync the log. Returns 0 or -1. */
static int drain_events(struct gpiod_line_request *req,
			struct gpiod_edge_event_buffer *buf)
{
	int n = gpiod_line_request_read_edge_events(req, buf, EVENT_BUF);

	if (n < 0) {
		perror("gpiod_line_request_read_edge_events");
		return -1;
	}
	for (int i = 0; i < n; i++) {
		struct gpiod_edge_event *ev =
			gpiod_edge_event_buffer_get_event(buf, (unsigned long)i);
		unsigned int offset = gpiod_edge_event_get_line_offset(ev);
		const struct sensor *s = sensor_by_offset(offset);
		int rising = gpiod_edge_event_get_event_type(ev) ==
			     GPIOD_EDGE_EVENT_RISING_EDGE;

		if (!s) {
			/* Cannot happen: we only requested table lines. */
			fprintf(stderr, "event on unexpected line %u\n", offset);
			continue;
		}
		if (record_state(s, rising ? "rising" : "falling",
				 gpiod_edge_event_get_timestamp_ns(ev),
				 rising) < 0)
			return -1;
	}
	return sync_log(); /* one fsync per batch, not per line */
}

/*
 * Record the current level of every sensor and store it in levels[]
 * (1 = HIGH), indexed like sensors[]. Returns 0 or -1 on error.
 */
static int record_initial_states(struct gpiod_line_request *req,
				 int levels[])
{
	uint64_t now = mono_now_ns();

	for (size_t i = 0; i < NUM_SENSORS; i++) {
		const struct sensor *s = &sensors[i];
		enum gpiod_line_value val =
			gpiod_line_request_get_value(req, s->offset);

		if (val == GPIOD_LINE_VALUE_ERROR) {
			perror("gpiod_line_request_get_value");
			return -1;
		}
		levels[i] = val == GPIOD_LINE_VALUE_ACTIVE;
		if (record_state(s, "initial", now, levels[i]) < 0)
			return -1;
	}
	return 0;
}

/*
 * Polling mode: every interval_ms, read all sensor levels in one call and
 * record each one that differs from levels[] (the last recorded levels,
 * updated here). The timestamp is the sample time, i.e. when the change
 * was observed, not when it physically happened. A change that reverts
 * between two samples is missed, and a late wakeup (scheduling, or a slow
 * write or fsync of the previous sample) delays the next observation.
 *
 * Debounce: kernel debounce is not requested in this mode (see
 * add_sensor_lines). Instead a sensor with debounce_us set (the door)
 * must read its new level on every sample for at least that long before
 * the change is recorded; one sample back at the old level cancels it.
 * Its recorded time is therefore when the change was confirmed, at least
 * one debounce period after it was first observed.
 *
 * Returns 0 when a stop is requested, -1 on error.
 */
static int watch_polling(struct gpiod_line_request *req, int levels[],
			 long interval_ms)
{
	unsigned int offsets[NUM_SENSORS];
	enum gpiod_line_value vals[NUM_SENSORS];
	int pending[NUM_SENSORS] = { 0 };          /* new level seen, not stable yet */
	uint64_t pending_since[NUM_SENSORS] = { 0 };
	uint64_t interval_ns = (uint64_t)interval_ms * 1000000ull;
	uint64_t next = mono_now_ns();

	for (size_t i = 0; i < NUM_SENSORS; i++)
		offsets[i] = sensors[i].offset;

	while (!stop_requested) {
		uint64_t now = mono_now_ns();
		int changed = 0;

		/* Fixed-rate deadlines; if we fell behind, sample right away. */
		next += interval_ns;
		if (next < now)
			next = now;
		struct timespec ts = {
			.tv_sec = (time_t)(next / 1000000000ull),
			.tv_nsec = (long)(next % 1000000000ull),
		};
		int err = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts,
					  NULL);

		if (err == EINTR)
			continue; /* signal: loop re-checks the flag */
		if (err) {
			fprintf(stderr, "clock_nanosleep: %s\n", strerror(err));
			return -1;
		}

		if (gpiod_line_request_get_values_subset(req, NUM_SENSORS,
							 offsets, vals) < 0) {
			perror("gpiod_line_request_get_values_subset");
			return -1;
		}
		now = mono_now_ns();

		for (size_t i = 0; i < NUM_SENSORS; i++) {
			const struct sensor *s = &sensors[i];
			int high = vals[i] == GPIOD_LINE_VALUE_ACTIVE;

			if (high == levels[i]) {
				pending[i] = 0; /* unchanged, or bounced back */
				continue;
			}
			if (s->debounce_us > 0) {
				if (!pending[i]) {
					pending[i] = 1;
					pending_since[i] = now;
					continue;
				}
				if (now - pending_since[i] <
				    (uint64_t)s->debounce_us * 1000ull)
					continue; /* not stable long enough */
			}
			pending[i] = 0;
			levels[i] = high;
			if (record_state(s, "polled", now, high) < 0)
				return -1;
			changed = 1;
		}
		if (changed && sync_log() < 0)
			return -1;
	}
	return 0;
}

/*
 * Timing test (-t). Both modes measure from the time Linux recorded the
 * beam_lo change (the edge event's timestamp) to the time this program
 * noticed it, both CLOCK_MONOTONIC. That excludes any delay between the
 * beam being cut and Linux recording it.
 *
 *   edge     noticed = when the read that returned the event finished.
 *   polling  noticed = when the first check to read the new level finished.
 *            Edge events are on only as a reference: they are collected
 *            after each check and never wake the loop or change its timing.
 *
 * Nothing is written until the run ends. Everything is kept in memory and
 * timing.c then decides which check noticed which change.
 */
struct timing_run {
	struct t_event *ev;
	struct t_sample *samples; /* polling only */
	uint64_t *scratch;
	size_t nev;
	size_t nsamples;
};

static void timing_free(struct timing_run *run)
{
	free(run->ev);
	free(run->samples);
	free(run->scratch);
}

/* memset touches every page now, so the run itself takes no page faults. */
static void *alloc_touched(size_t bytes)
{
	void *p = malloc(bytes);

	if (p)
		memset(p, 1, bytes);
	return p;
}

static int timing_alloc(struct timing_run *run)
{
	run->ev = alloc_touched(TIMING_EVENTS * sizeof(*run->ev));
	run->samples = alloc_touched(TIMING_SAMPLES * sizeof(*run->samples));
	run->scratch = alloc_touched(TIMING_EVENTS * sizeof(*run->scratch));
	if (!run->ev || !run->samples || !run->scratch) {
		perror("malloc");
		return -1;
	}
	return 0;
}

static int timing_full(const struct timing_run *run)
{
	if (run->nev + EVENT_BUF <= TIMING_EVENTS &&
	    run->nsamples < TIMING_SAMPLES)
		return 0;
	fprintf(stderr, "sensortest: timing memory full, ending the run early\n");
	return 1;
}

/* Read waiting events into the run, noting when the read finished. */
static int timing_read_events(struct gpiod_line_request *req,
			      struct gpiod_edge_event_buffer *buf,
			      struct timing_run *run)
{
	int n = gpiod_line_request_read_edge_events(req, buf, EVENT_BUF);
	uint64_t now = mono_now_ns(); /* before anything else */

	if (n < 0) {
		perror("gpiod_line_request_read_edge_events");
		return -1;
	}
	for (int i = 0; i < n; i++) {
		struct gpiod_edge_event *ge =
			gpiod_edge_event_buffer_get_event(buf, (unsigned long)i);

		run->ev[run->nev++] = (struct t_event){
			.ref_ns = gpiod_edge_event_get_timestamp_ns(ge),
			.noticed_ns = now,
			.seq = gpiod_edge_event_get_line_seqno(ge),
			.rising = gpiod_edge_event_get_event_type(ge) ==
				  GPIOD_EDGE_EVENT_RISING_EDGE,
		};
	}
	return 0;
}

static int time_edges(struct gpiod_line_request *req,
		      struct gpiod_edge_event_buffer *buf,
		      struct timing_run *run)
{
	struct pollfd pfd = {
		.fd = gpiod_line_request_get_fd(req),
		.events = POLLIN,
	};

	while (!stop_requested && !timing_full(run)) {
		int pr = poll(&pfd, 1, POLL_MS);

		if (pr < 0 && errno != EINTR) {
			perror("poll");
			return -1;
		}
		if (pr <= 0)
			continue;
		if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
			fprintf(stderr, "poll: error on line request fd\n");
			return -1;
		}
		if (timing_read_events(req, buf, run) < 0)
			return -1;
	}
	return 0;
}

/* The same fixed-rate loop and three-line read as watch_polling. */
static int time_polling(struct gpiod_line_request *req,
			struct gpiod_edge_event_buffer *buf,
			struct timing_run *run, long interval_ms)
{
	unsigned int offsets[NUM_SENSORS];
	enum gpiod_line_value vals[NUM_SENSORS];
	uint64_t interval_ns = (uint64_t)interval_ms * 1000000ull;
	uint64_t next = mono_now_ns();

	for (size_t i = 0; i < NUM_SENSORS; i++)
		offsets[i] = sensors[i].offset;

	while (!stop_requested && !timing_full(run)) {
		uint64_t now = mono_now_ns();
		struct t_sample s;
		int waiting;

		next += interval_ns;
		if (next < now)
			next = now;
		struct timespec ts = {
			.tv_sec = (time_t)(next / 1000000000ull),
			.tv_nsec = (long)(next % 1000000000ull),
		};
		int err = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts,
					  NULL);

		if (err == EINTR)
			continue;
		if (err) {
			fprintf(stderr, "clock_nanosleep: %s\n", strerror(err));
			return -1;
		}

		s.start_ns = mono_now_ns();
		if (gpiod_line_request_get_values_subset(req, NUM_SENSORS,
							 offsets, vals) < 0) {
			perror("gpiod_line_request_get_values_subset");
			return -1;
		}
		s.end_ns = mono_now_ns();
		s.high = vals[TIMING_SENSOR] == GPIOD_LINE_VALUE_ACTIVE;
		run->samples[run->nsamples++] = s;

		/* Only now look for reference events; a 0 timeout never waits. */
		waiting = gpiod_line_request_wait_edge_events(req, 0);
		if (waiting < 0 && errno != EINTR) {
			perror("gpiod_line_request_wait_edge_events");
			return -1;
		}
		if (waiting > 0 && timing_read_events(req, buf, run) < 0)
			return -1;
	}
	return 0;
}

/* Classify the run, write every change to the CSV, and print the summary. */
static int timing_report(struct timing_run *run, int polling, long interval_ms)
{
	size_t unreferenced = 0;
	uint64_t max_gap = 0;
	struct t_summary sum;
	char wall[48];
	char text[1024];
	char line[LOG_LINE];
	int len;

	if (polling)
		unreferenced = t_classify_polled(run->ev, run->nev,
						 run->samples, run->nsamples);
	else
		t_classify_edges(run->ev, run->nev);
	sum = t_summarize(run->ev, run->nev, run->scratch);
	sum.unreferenced = unreferenced;
	for (size_t j = 1; j < run->nsamples; j++) {
		uint64_t gap = run->samples[j].start_ns -
			       run->samples[j - 1].start_ns;

		if (gap > max_gap)
			max_gap = gap;
	}

	format_wall_time(wall, sizeof(wall));
	len = snprintf(text, sizeof(text),
		"# sensortest timing test, live beam_lo (GPIO17), ended %s\n"
		"# mode=%s", wall, polling ? "polling" : "edge-events");
	if (polling)
		len += snprintf(text + len, sizeof(text) - (size_t)len,
			" interval=%ldms checks=%zu longest_gap_ms=%.3f\n"
			"# Linux edge recording was ON during this polling run, "
			"only to provide reference times",
			interval_ms, run->nsamples, (double)max_gap / 1e6);
	len += snprintf(text + len, sizeof(text) - (size_t)len,
		"\n# samples=%zu missed=%zu ambiguous=%zu boundary=%zu "
		"lost_records=%zu unreferenced=%zu\n",
		sum.count[T_OK], sum.count[T_MISSED], sum.count[T_AMBIGUOUS],
		sum.count[T_BOUNDARY], sum.lost, sum.unreferenced);
	if (sum.count[T_OK] > 0)
		len += snprintf(text + len, sizeof(text) - (size_t)len,
			"# latency_ms mean=%.3f median=%.3f p95=%.3f max=%.3f\n",
			sum.mean_ns / 1e6, sum.median_ns / 1e6,
			(double)sum.p95_ns / 1e6, (double)sum.max_ns / 1e6);
	else
		len += snprintf(text + len, sizeof(text) - (size_t)len,
			"# no usable samples\n");

	fputs(text, stdout);
	if (write_all(log_fd, text, (size_t)len) < 0)
		goto fail;
	len = snprintf(line, sizeof(line),
		       "seq,change,recorded_ns,noticed_ns,latency_ns,status\n");
	if (write_all(log_fd, line, (size_t)len) < 0)
		goto fail;
	for (size_t i = 0; i < run->nev; i++) {
		const struct t_event *e = &run->ev[i];

		len = snprintf(line, sizeof(line), "%lu,%s,%llu,", e->seq,
			       e->rising ? "clear" : "blocked",
			       (unsigned long long)e->ref_ns);
		if (e->noticed_ns)
			len += snprintf(line + len, sizeof(line) - (size_t)len,
					"%llu,%lld,",
					(unsigned long long)e->noticed_ns,
					(long long)e->noticed_ns -
					(long long)e->ref_ns);
		else
			len += snprintf(line + len, sizeof(line) - (size_t)len,
					",,");
		len += snprintf(line + len, sizeof(line) - (size_t)len, "%s\n",
				t_status_name(e->status));
		if (write_all(log_fd, line, (size_t)len) < 0)
			goto fail;
	}
	return sync_log();

fail:
	fprintf(stderr, "sensortest: write %s: %s\n", log_path,
		strerror(errno));
	return -1;
}

static int run_timing(struct gpiod_line_request *req, int polling,
		      long interval_ms)
{
	struct timing_run run = { 0 };
	struct gpiod_edge_event_buffer *buf =
		gpiod_edge_event_buffer_new(EVENT_BUF);
	int ret = -1;

	if (!buf) {
		perror("gpiod_edge_event_buffer_new");
		return -1;
	}
	if (timing_alloc(&run) == 0 &&
	    (polling ? time_polling(req, buf, &run, interval_ms)
		     : time_edges(req, buf, &run)) == 0)
		ret = timing_report(&run, polling, interval_ms);
	timing_free(&run);
	gpiod_edge_event_buffer_free(buf);
	return ret;
}

/* Parse a -i value: a whole number of ms in 1..MAX. Returns it or -1. */
static long parse_interval_ms(const char *arg)
{
	char *end;
	long ms;

	errno = 0;
	ms = strtol(arg, &end, 10);
	if (errno != 0 || end == arg || *end != '\0' || ms < 1 ||
	    ms > MAX_POLL_INTERVAL_MS)
		return -1;
	return ms;
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"usage: %s [-p [-i ms]] [logfile]\n"
		"       %s -t [-p [-i ms]] newfile.csv\n"
		"  (default)  wait for GPIO edge events\n"
		"  -p         poll GPIO levels instead of using edge events\n"
		"  -i ms      polling interval, 1-%d ms (default %d; needs -p)\n"
		"  -t         time how fast beam_lo changes are noticed\n"
		"  logfile    append events here (default %s)\n",
		prog, prog, MAX_POLL_INTERVAL_MS, DEFAULT_POLL_INTERVAL_MS,
		DEFAULT_LOG);
}

int main(int argc, char **argv)
{
	struct gpiod_chip *chip = NULL;
	struct gpiod_line_settings *settings = NULL;
	struct gpiod_line_config *line_cfg = NULL;
	struct gpiod_request_config *req_cfg = NULL;
	struct gpiod_line_request *req = NULL;
	struct gpiod_edge_event_buffer *evbuf = NULL;
	int levels[NUM_SENSORS];
	int polling = 0;
	int timing = 0;
	int interval_given = 0;
	long interval_ms = DEFAULT_POLL_INTERVAL_MS;
	char mode_line[96];
	int opt;
	int ret = EXIT_FAILURE;

	/* Parse everything before opening the log, so bad usage creates nothing. */
	while ((opt = getopt(argc, argv, "pi:t")) != -1) {
		switch (opt) {
		case 'p':
			polling = 1;
			break;
		case 't':
			timing = 1;
			break;
		case 'i':
			interval_ms = parse_interval_ms(optarg);
			if (interval_ms < 0) {
				fprintf(stderr, "%s: -i needs a whole number "
					"of ms from 1 to %d, got '%s'\n",
					argv[0], MAX_POLL_INTERVAL_MS, optarg);
				return EXIT_FAILURE;
			}
			interval_given = 1;
			break;
		default: /* getopt already printed what was wrong */
			usage(argv[0]);
			return EXIT_FAILURE;
		}
	}
	if (interval_given && !polling) {
		fprintf(stderr, "%s: -i only applies with -p\n", argv[0]);
		usage(argv[0]);
		return EXIT_FAILURE;
	}
	if (timing && argc - optind != 1) {
		fprintf(stderr, "%s: -t needs the name of a new file\n",
			argv[0]);
		usage(argv[0]);
		return EXIT_FAILURE;
	}
	if (argc - optind > 1) {
		usage(argv[0]);
		return EXIT_FAILURE;
	}
	if (argc - optind == 1)
		log_path = argv[optind];

	if (install_signal_handlers() < 0)
		return EXIT_FAILURE;

	/*
	 * Append so earlier runs are kept. 0600: the event log reveals when
	 * someone is home, so only the owner may read it. The mode applies
	 * only when the file is created; an existing file keeps its mode.
	 * A timing run must start a new file, so two runs never mix.
	 */
	log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC |
		      (timing ? O_EXCL : 0), 0600);
	if (log_fd < 0) {
		fprintf(stderr, "sensortest: open %s: %s\n", log_path,
			strerror(errno));
		goto out;
	}

	chip = gpiod_chip_open(CHIP_PATH);
	if (!chip) {
		perror("gpiod_chip_open " CHIP_PATH);
		goto out;
	}

	/*
	 * Settings shared by every line: input, and in edge mode both edges
	 * with monotonic timestamps. Polling requests no edge detection, so
	 * the kernel generates no edge events for it. Bias and debounce are
	 * set per sensor in add_sensor_lines.
	 */
	settings = gpiod_line_settings_new();
	if (!settings) {
		perror("gpiod_line_settings_new");
		goto out;
	}
	if (gpiod_line_settings_set_direction(settings,
					      GPIOD_LINE_DIRECTION_INPUT)) {
		perror("gpiod_line_settings_set_direction");
		goto out;
	}
	if (!polling &&
	    (gpiod_line_settings_set_edge_detection(settings,
						    GPIOD_LINE_EDGE_BOTH) ||
	     gpiod_line_settings_set_event_clock(settings,
						 GPIOD_LINE_CLOCK_MONOTONIC))) {
		perror("gpiod_line_settings_set_*");
		goto out;
	}

	line_cfg = gpiod_line_config_new();
	if (!line_cfg) {
		perror("gpiod_line_config_new");
		goto out;
	}
	if (add_sensor_lines(line_cfg, settings, !polling, timing) < 0)
		goto out;

	req_cfg = gpiod_request_config_new();
	if (!req_cfg) {
		perror("gpiod_request_config_new");
		goto out;
	}
	gpiod_request_config_set_consumer(req_cfg, CONSUMER);
	if (timing)
		gpiod_request_config_set_event_buffer_size(req_cfg,
							   TIMING_QUEUE);

	req = gpiod_chip_request_lines(chip, req_cfg, line_cfg);
	if (!req) {
		perror("gpiod_chip_request_lines (line busy or no permission?)");
		goto out;
	}

	if (timing) {
		printf("sensortest: timing %s (%s). Ctrl+C to stop.\n",
		       sensors[TIMING_SENSOR].name,
		       polling ? "polling" : "edge events");
		fflush(stdout);
		if (run_timing(req, polling, interval_ms) == 0)
			ret = EXIT_SUCCESS;
		goto out;
	}

	if (polling)
		snprintf(mode_line, sizeof(mode_line),
			 "mode polling interval=%ldms "
			 "(times are when a change was observed)", interval_ms);
	else
		snprintf(mode_line, sizeof(mode_line), "mode edge-events");

	printf("sensortest: watching %zu lines on %s (%s), logging to %s. "
	       "Ctrl+C to stop.\n", NUM_SENSORS, CHIP_PATH,
	       polling ? "polling" : "edge events", log_path);
	/*
	 * Initial states are read after the request. In edge mode, a change
	 * after the request is also queued as an edge event (unless the
	 * kernel's event queue overflows), so the gap between the request
	 * and this read does not hide it. Polling has no such guarantee: it
	 * only sees the levels present at each sample.
	 */
	if (record_marker("start") < 0 || record_marker(mode_line) < 0 ||
	    record_initial_states(req, levels) < 0 || sync_log() < 0)
		goto out;

	if (polling) {
		if (watch_polling(req, levels, interval_ms) < 0)
			goto out;
	} else {
		evbuf = gpiod_edge_event_buffer_new(EVENT_BUF);
		if (!evbuf) {
			perror("gpiod_edge_event_buffer_new");
			goto out;
		}

		struct pollfd pfd = {
			.fd = gpiod_line_request_get_fd(req),
			.events = POLLIN,
		};

		while (!stop_requested) {
			int pr = poll(&pfd, 1, POLL_MS);

			if (pr < 0) {
				if (errno == EINTR)
					continue; /* signal: loop re-checks the flag */
				perror("poll");
				goto out;
			}
			if (pr == 0)
				continue; /* timeout, nothing happened */
			if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
				fprintf(stderr, "poll: error on line request fd\n");
				goto out;
			}
			if (drain_events(req, evbuf) < 0)
				goto out;
		}
	}

	printf("sensortest: stop requested, releasing GPIO lines\n");
	if (record_marker("stop") < 0 || sync_log() < 0)
		goto out;
	ret = EXIT_SUCCESS;

out:
	/* Free in reverse order of creation; all are safe to skip if NULL. */
	if (evbuf)
		gpiod_edge_event_buffer_free(evbuf);
	if (req)
		gpiod_line_request_release(req);
	if (req_cfg)
		gpiod_request_config_free(req_cfg);
	if (line_cfg)
		gpiod_line_config_free(line_cfg);
	if (settings)
		gpiod_line_settings_free(settings);
	if (chip)
		gpiod_chip_close(chip);
	if (log_fd >= 0)
		close(log_fd); /* data was already fsync'd on success */
	return ret;
}
