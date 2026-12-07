/*
 * hub.c - the central process (Mechanism E): starts one sensor worker per
 * sensor, receives their messages, puts readings in time order through
 * order.c (which runs the classifier), and is the only log writer.
 *
 *   hub [-w worker] [-l logfile] [-P ms] [-R secs] [-S KiB]
 *
 *   -w  worker program (default ../sensord/sensord)
 *   -l  log file, appended (default hub.log); mode 0600 since it shows
 *       when people are home
 *   -P  worker progress interval in ms, 1-1500 (default 200), passed to
 *       each worker; at most half the 3 s stall timeout
 *   -R  health report interval in seconds, 1-3600 (default 900)
 *   -S  rotate the log at this size in KiB, 1-1048576 (default 16384)
 *   -F  warn when the log's file system has less than this many MB free,
 *       0-1048576 (default 200; 0: never warn)
 *
 * Each worker gets its own socketpair(AF_UNIX, SOCK_SEQPACKET); every
 * descriptor the hub opens is close-on-exec, and the worker's end is
 * moved to fd 3 just before exec, so no worker holds another worker's
 * connection or the log. Messages, socket EOF, and exit statuses all go
 * to the ordering module; its output records are what the log shows.
 *
 * RESTART: a failed worker is stopped (if the ordering module asks), its
 * sensor is logged as unavailable, and once the old process has been
 * reaped (SIGKILL if it has not exited REAP_NS after failing) a
 * replacement with the next gen is started after a backoff: 0.5 s,
 * doubling to 30 s for workers that keep failing, back to 0.5 s once a
 * worker ran 60 s. The hub never sleeps for this; supervise() checks
 * once per loop pass. No restarts once a stop was requested.
 *
 * HEALTH (roadmap J2): every -R seconds (first one FIRST_REPORT_NS after
 * start, and once more when stopping) the hub logs one "health hub" line
 * (uptime, its RSS and CPU time, workers up, restarts, episodes per label,
 * and the ordering counters) and one "health <sensor>" line per sensor
 * (up or down, gen, pid, restart count, time since its last PROGRESS, its
 * RSS and CPU time, readings received, and the worker's edge, lost-edge
 * and resync counts summed over every gen). RSS and CPU come from
 * /proc/<pid>/status and /proc/<pid>/stat; a worker that is exiting shows
 * "?" instead.
 *
 * STARTUP ERRORS (roadmap J3): a worker program that cannot be run is
 * reported with the exec error (errno sent back on a close-on-exec pipe);
 * worker ERROR codes are logged with what they mean and the GPIO; a HELLO
 * whose pid or GPIO is not what the hub started is a protocol error.
 * A non-fatal ERROR that repeats (same sensor, gen, code) within
 * ERR_WINDOW_NS of the last one logged in full is counted, not logged;
 * once the window ends, one "repeated N more times" line gives the count.
 *
 * LOG RETENTION (J3, DESIGN.md section 4): before a line would take the
 * log past -S, the hub fsyncs it and renames it to the first free
 * "<log>.N" (link(), which never replaces an existing file), then starts a
 * new log, mode 0600, whose first line names the old one. Nothing is ever
 * deleted or cut. If renaming fails the hub keeps writing to the same file.
 * Each health report shows the free space (disk_free=) and adds a
 * "low-disk" line while it is below -F: the hub warns, it never deletes.
 *
 * SIGINT/SIGTERM: SIGTERM to every worker, collect their BYE and exit
 * (SIGKILL after 3 s), then a final ordering step with every worker down,
 * and a "hub stop" line. Exit status 0 after an orderly stop, 1 if the
 * log could not be written.
 */
#define _POSIX_C_SOURCE 200809L

#include "order.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LOOP_MS 100              /* max poll wait: reaping, timeouts */
#define SHUTDOWN_NS 3000000000ull /* SIGKILL workers still up after this */
#define REAP_NS 3000000000ull     /* failed worker not exited: SIGKILL */
#define BACKOFF_MIN_NS 500000000ull    /* first restart delay */
#define BACKOFF_MAX_NS 30000000000ull  /* cap for repeated failures */
#define BACKOFF_RESET_NS 60000000000ull /* ran this long: back to min */
#define FIRST_REPORT_NS 5000000000ull  /* first health report after start */
#define REPORT_DEFAULT_S 900u          /* 15 min: well inside "hourly" */
#define REPORT_MAX_S 3600u
#define LOG_LINE 512
#define P_MAX_MS 1500u                 /* half of ORD_DEFAULT_STALL_NS */
#define LOG_LIMIT_DEFAULT_KIB 16384u   /* 16 MiB per log file */
#define LOG_LIMIT_MAX_KIB 1048576u     /* 1 GiB */
#define ERR_WINDOW_NS 1000000000ull    /* repeated ERRORs: one line per 1 s */
#define LOW_DISK_DEFAULT_MB 200u
#define LOW_DISK_MAX_MB 1048576u

static const char *const names[CLS_NUM_SENSORS] = {
	"beam_lo", "beam_hi", "door"
};
/* The line each worker must report in HELLO (CLAUDE.md hardware table). */
static const unsigned gpios[CLS_NUM_SENSORS] = { 17, 22, 27 };

struct slot {
	pid_t pid;      /* 0 once reaped (or never started) */
	int sock;       /* hub end, -1 once closed */
	uint32_t gen;
	int failed;     /* worker failed (or could not start): needs restart */
	int kill;       /* ... and the ordering module asked for SIGKILL */
	int reap_killed;     /* SIGKILL sent because it outlived REAP_NS */
	uint64_t started_ns; /* fork time of the current gen */
	uint64_t failed_at;  /* when it failed */
	uint64_t backoff_ns; /* delay used for the last restart (0: none) */
	uint64_t restart_at; /* next restart due (0: not scheduled yet) */
	unsigned restarts;   /* replacements started so far */
	/* health report (J2) */
	uint64_t progress_rx;    /* when the current gen's last PROGRESS came */
	uint64_t readings_rx;    /* readings logged for this sensor, all gens */
	struct dm_msg progress;  /* current gen's latest PROGRESS counters */
	uint64_t edges_base, lost_base, resyncs_base; /* earlier gens' totals */
	/* repeated non-fatal ERRORs (J3): last one logged in full */
	uint32_t err_gen;
	unsigned err_code;     /* 0: no window open */
	uint64_t err_at;       /* when it was logged */
	unsigned err_repeats;  /* same error since, not logged yet */
};

static struct slot slots[CLS_NUM_SENSORS];
static struct ord o;
static uint64_t t_start;                     /* hub start, for uptime */
static uint64_t ep_by_class[CLS_UNCERTAIN + 1], ep_degraded;
static volatile sig_atomic_t stop_requested;
static int log_fd = -1;
static int log_dirty, log_broken;
static const char *log_path = "hub.log";
static uint64_t log_size, log_limit;   /* bytes in the current file; -S */
static unsigned next_rot = 1;          /* first <log>.N to try */
static int exec_warned;                /* "cannot run" printed to stderr */
static uint64_t low_disk_bytes;        /* -F */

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

#define SEC(ns) (unsigned long long)((ns) / 1000000000ull), \
		(unsigned long long)((ns) % 1000000000ull)

static void rotate_log(void);

/* Format one line: wall time, hub monotonic time, then the text. */
static int format_line(char *line, const char *fmt, va_list ap)
{
	char secs[32];
	struct timespec ts;
	struct tm tm;
	int n;

	clock_gettime(CLOCK_REALTIME, &ts);
	localtime_r(&ts.tv_sec, &tm);
	strftime(secs, sizeof(secs), "%Y-%m-%d %H:%M:%S", &tm);
	n = snprintf(line, LOG_LINE, "%s.%03ld [mono %llu.%09llu] ", secs,
		     ts.tv_nsec / 1000000L, SEC(mono_now()));
	n += vsnprintf(line + n, LOG_LINE - (size_t)n - 1, fmt, ap);
	if (n > LOG_LINE - 2)
		n = LOG_LINE - 2;
	line[n++] = '\n';
	return n;
}

static void logf_(const char *fmt, ...)
{
	char line[LOG_LINE];
	va_list ap, again;
	int n;

	if (log_broken)
		return;
	va_start(ap, fmt);
	va_copy(again, ap);
	n = format_line(line, fmt, ap);
	if (log_limit && log_size > 0 && log_size + (uint64_t)n > log_limit) {
		rotate_log();
		/* stamp it again: the new file's first line came after it */
		n = format_line(line, fmt, again);
	}
	va_end(again);
	va_end(ap);
	log_size += (uint64_t)n;
	for (const char *p = line; n > 0;) {
		ssize_t w = write(log_fd, p, (size_t)n);

		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0) {
			fprintf(stderr, "hub: write %s: %s\n", log_path,
				strerror(errno));
			log_broken = 1;
			stop_requested = 1;
			return;
		}
		p += w;
		n -= (int)w;
	}
	log_dirty = 1;
}

/* The directory holding the log ("." if the path has none). */
static const char *log_dir(void)
{
	static char dir[4096];
	const char *slash = strrchr(log_path, '/');

	if (!slash)
		snprintf(dir, sizeof(dir), ".");
	else
		snprintf(dir, sizeof(dir), "%.*s",
			 slash == log_path ? 1 : (int)(slash - log_path),
			 log_path);
	return dir;
}

/* fsync the directory holding the log, so a rename survives power loss. */
static void sync_log_dir(void)
{
	int fd;

	if ((fd = open(log_dir(), O_RDONLY | O_CLOEXEC)) >= 0) {
		fsync(fd);
		close(fd);
	}
}

/* Move the full log to the first free <log>.N and start a new one. Never
 * replaces or deletes a file; on any error keep the current log open. */
static void rotate_log(void)
{
	char old[4096];
	int fd;

	if (fsync(log_fd) < 0) /* everything up to here is on disk */
		return;        /* sync_log() reports it */
	for (;;) {
		snprintf(old, sizeof(old), "%s.%u", log_path, next_rot);
		if (link(log_path, old) == 0)
			break;
		if (errno != EEXIST || next_rot == UINT32_MAX) {
			fprintf(stderr, "hub: rotate %s -> %s: %s; rotation "
				"off, still writing to %s\n", log_path, old,
				strerror(errno), log_path);
			log_limit = 0;
			return;
		}
		next_rot++;
	}
	next_rot++;
	/* log_fd stays on the old file (now also named `old`) until the new
	 * one exists, so a failure below loses no line. */
	if (unlink(log_path) < 0 ||
	    (fd = open(log_path, O_WRONLY | O_CREAT | O_EXCL | O_APPEND |
			O_CLOEXEC, 0600)) < 0) {
		fprintf(stderr, "hub: rotate %s: %s; rotation off, still "
			"writing to %s\n", log_path, strerror(errno), old);
		log_limit = 0;
		return;
	}
	close(log_fd);
	log_fd = fd;
	log_size = 0;
	sync_log_dir();
	logf_("log-continued from %s (rotated at %llu bytes)", old,
	      (unsigned long long)log_limit);
}

static void sync_log(void)
{
	if (log_dirty && !log_broken && fsync(log_fd) < 0) {
		fprintf(stderr, "hub: fsync %s: %s\n", log_path,
			strerror(errno));
		log_broken = 1;
		stop_requested = 1;
	}
	log_dirty = 0;
}

static const char *state_word(enum cls_sensor s, unsigned st)
{
	switch (st) {
	case CLS_INACTIVE: return s == CLS_DOOR ? "closed" : "clear";
	case CLS_ACTIVE:   return s == CLS_DOOR ? "open" : "blocked";
	case CLS_UNKNOWN:  return "unknown";
	}
	return "?";
}

static const char *kind_word(unsigned kind)
{
	switch (kind) {
	case DM_INITIAL: return "initial";
	case DM_EDGE:    return "edge";
	case DM_RESYNC:  return "resync";
	}
	return "?";
}

/* What a worker ERROR code means (enum dm_error in msg.h). */
static const char *error_text(unsigned code)
{
	switch (code) {
	case DM_ERR_GPIO_OPEN:
		return "GPIO chip could not be opened";
	case DM_ERR_GPIO_REQUEST:
		return "line request refused: line busy (sensortest, gpiomon, "
		       "or another hub running?) or no permission";
	case DM_ERR_GPIO_READ:
		return "reading the line failed";
	case DM_ERR_STARTUP_UNSTABLE:
		return "line kept changing at startup; initial state unknown";
	case DM_ERR_EVENTS_LOST:
		return "edge events lost (sequence gap or repeated edge)";
	}
	return "unknown error code";
}

/* Close a sensor's repeated-error window: log how many repeats were not
 * logged in full (if any). `all`: close it even if it is still open. */
static void flush_repeats(enum cls_sensor s, uint64_t now, int all)
{
	struct slot *sl = &slots[s];

	if (!sl->err_code || (!all && now - sl->err_at < ERR_WINDOW_NS))
		return;
	if (sl->err_repeats)
		logf_("worker-error %s gen=%u code=%u repeated %u more times "
		      "in the last %llums: GPIO%u %s", names[s], sl->err_gen,
		      sl->err_code, sl->err_repeats,
		      (unsigned long long)((now - sl->err_at) / 1000000ull),
		      gpios[s], error_text(sl->err_code));
	sl->err_code = 0;
	sl->err_repeats = 0;
}

/* ---- ordering module output -> log and actions ---- */

static void on_order(void *ctx, const struct ord_out *r)
{
	const char *n = names[r->sensor < CLS_NUM_SENSORS ? r->sensor : 0];

	(void)ctx;
	switch (r->type) {
	case ORD_OUT_APPLIED:
		/* Worker readings were logged on arrival; log only what the
		 * hub itself fed (a sensor becoming unavailable). */
		if (r->u.applied.origin == ORD_ORIGIN_HUB)
			logf_("unavailable %s gen=%u: classifier sees it as "
			      "unknown from t=%llu.%09llu", n, r->gen,
			      SEC(r->u.applied.t_ns));
		break;
	case ORD_OUT_EPISODE: {
		const struct cls_episode *e = &r->u.episode.ep;

		if ((unsigned)e->cls <= CLS_UNCERTAIN)
			ep_by_class[e->cls]++;
		if (e->flags & CLS_FLAG_DEGRADED)
			ep_degraded++;
		logf_("episode #%llu %s door=%s start=%llu.%09llu "
		      "end=%llu.%09llu lo=%llums hi=%llums both=%llums%s%s "
		      "decided=%llu.%09llu",
		      (unsigned long long)r->u.episode.id,
		      cls_class_name(e->cls), cls_door_name(e->door),
		      SEC(e->start_ns), SEC(e->end_ns),
		      (unsigned long long)(e->lo_ns / 1000000ull),
		      (unsigned long long)(e->hi_ns / 1000000ull),
		      (unsigned long long)(e->both_ns / 1000000ull),
		      e->flags & CLS_FLAG_DEGRADED ? " DEGRADED" : "",
		      e->flags & CLS_FLAG_TIMED_OUT ? " TIMED-OUT" : "",
		      SEC(r->u.episode.decision_ns));
		break;
	}
	case ORD_OUT_TIMING_FAULT:
		logf_("timing-fault %s gen=%u seq=%u t=%llu.%09llu "
		      "promise=%llu.%09llu classifier=%llu.%09llu "
		      "affects_results=%s", n, r->gen, r->u.fault.seq,
		      SEC(r->u.fault.t_event_ns), SEC(r->u.fault.promise_ns),
		      SEC(r->u.fault.cls_ns),
		      r->u.fault.affects_results ? "yes" : "no");
		break;
	case ORD_OUT_INVALIDATE:
		logf_("invalidate episodes decided at or after "
		      "%llu.%09llu, up to #%llu (classifier at %llu.%09llu)",
		      SEC(r->u.invalidate.from_ns),
		      (unsigned long long)r->u.invalidate.through_id,
		      SEC(r->u.invalidate.cls_ns));
		break;
	case ORD_OUT_DISCARDED:
		logf_("discarded %s gen=%u seq=%u t=%llu.%09llu reason=%s", n,
		      r->gen, r->u.discarded.seq,
		      SEC(r->u.discarded.t_event_ns),
		      ord_reason_name(r->u.discarded.reason));
		break;
	case ORD_OUT_WORKER_ERROR: {
		uint64_t now = mono_now();

		if (r->sensor < CLS_NUM_SENSORS) {
			struct slot *sl = &slots[r->sensor];

			flush_repeats(r->sensor, now, 0); /* window over? */
			if (!r->u.error.fatal && sl->err_code &&
			    sl->err_code == r->u.error.code &&
			    sl->err_gen == r->gen) {
				sl->err_repeats++; /* counted, not logged */
				break;
			}
			flush_repeats(r->sensor, now, 1); /* other error */
			if (!r->u.error.fatal) {
				sl->err_code = r->u.error.code;
				sl->err_gen = r->gen;
				sl->err_at = now;
			}
		}
		logf_("worker-error %s gen=%u code=%u%s: GPIO%u %s", n, r->gen,
		      r->u.error.code, r->u.error.fatal ? " fatal" : "",
		      gpios[r->sensor < CLS_NUM_SENSORS ? r->sensor : 0],
		      error_text(r->u.error.code));
		break;
	}
	case ORD_OUT_WORKER_FAILED:
		if (r->sensor < CLS_NUM_SENSORS)
			flush_repeats(r->sensor, mono_now(), 1);
		logf_("worker-%s %s gen=%u reason=%s unknown_from=%llu.%09llu "
		      "kill=%s",
		      r->u.failed.reason == ORD_R_BYE ? "stopped" : "failed",
		      n, r->gen, ord_reason_name(r->u.failed.reason),
		      SEC(r->u.failed.unknown_ns),
		      r->u.failed.kill ? "yes" : "no");
		if (r->sensor < CLS_NUM_SENSORS &&
		    r->gen == slots[r->sensor].gen) {
			struct slot *sl = &slots[r->sensor];

			if (!sl->failed)
				sl->failed_at = mono_now();
			sl->failed = 1;
			sl->kill |= r->u.failed.kill;
		}
		break;
	}
}

/* Carry out what the ordering module asked for. */
static void act_on_failures(void)
{
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		struct slot *sl = &slots[s];

		if (!sl->failed)
			continue;
		if (sl->kill && sl->pid > 0) {
			kill(sl->pid, SIGKILL);
			sl->kill = 0;
		}
		if (sl->sock >= 0) {
			close(sl->sock); /* its later messages would be stale */
			sl->sock = -1;
		}
	}
}

/* ---- workers ---- */

/* Mark a slot whose worker could not be started, so supervise() retries
 * it with backoff (it counts as having run for no time at all). */
static int start_failed(struct slot *sl)
{
	sl->failed = 1;
	sl->failed_at = sl->started_ns = mono_now();
	return -1;
}

static int start_worker(enum cls_sensor s, const char *worker,
			const char *p_ms)
{
	struct slot *sl = &slots[s];
	char gen[16];
	int sv[2], ep[2], exec_err = 0;
	uint64_t t_fork;

	sl->gen++;
	sl->restart_at = 0;
	sl->reap_killed = 0;
	/* keep the old gen's worker counters in the totals; start fresh */
	sl->edges_base += sl->progress.edges;
	sl->lost_base += sl->progress.lost;
	sl->resyncs_base += sl->progress.resyncs;
	memset(&sl->progress, 0, sizeof(sl->progress));
	sl->progress_rx = 0;
	snprintf(gen, sizeof(gen), "%u", sl->gen);
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) {
		logf_("start-failed %s gen=%u: socketpair: %s", names[s],
		      sl->gen, strerror(errno));
		return start_failed(sl);
	}
	/* exec error pipe: closed by a successful exec (CLOEXEC), or the
	 * child writes errno into it before _exit(127). */
	if (pipe(ep) < 0) {
		ep[0] = ep[1] = -1;
	} else {
		fcntl(ep[0], F_SETFD, FD_CLOEXEC);
		fcntl(ep[1], F_SETFD, FD_CLOEXEC);
	}
	t_fork = mono_now();
	sl->pid = fork();
	if (sl->pid < 0) {
		logf_("start-failed %s gen=%u: fork: %s", names[s], sl->gen,
		      strerror(errno));
		sl->pid = 0;
		close(sv[0]);
		close(sv[1]);
		if (ep[0] >= 0) {
			close(ep[0]);
			close(ep[1]);
		}
		return start_failed(sl);
	}
	if (sl->pid == 0) {
		char *args[] = { (char *)worker, "-P", (char *)p_ms,
				 (char *)names[s], gen, NULL };
		int e;

		/* Only fd 3 survives exec; everything else is CLOEXEC. */
		if (ep[1] == 3 || (sv[1] == 3 ? fcntl(3, F_SETFD, 0) < 0 :
				   dup2(sv[1], 3) < 0)) {
			e = ep[1] == 3 ? EBADF : errno;
		} else {
			signal(SIGINT, SIG_DFL);
			signal(SIGTERM, SIG_DFL);
			execv(worker, args);
			e = errno;
		}
		if (ep[1] >= 0 && write(ep[1], &e, sizeof(e)) < 0)
			_exit(127);
		_exit(127);
	}
	close(sv[1]);
	if (ep[0] >= 0) {
		ssize_t r;

		close(ep[1]);
		do /* returns at exec (EOF) or exec failure: milliseconds */
			r = read(ep[0], &exec_err, sizeof(exec_err));
		while (r < 0 && errno == EINTR);
		if (r != (ssize_t)sizeof(exec_err))
			exec_err = 0;
		close(ep[0]);
	}
	sl->sock = sv[0];
	sl->failed = sl->kill = 0;
	sl->started_ns = t_fork;
	if (ord_worker_started(&o, s, sl->gen, t_fork) < 0) {
		/* Should not happen: the sensor is down, gen is new, and
		 * t_fork is fresh. Do not run a worker the ordering module
		 * does not know about; reap it and try again later. */
		logf_("start-rejected %s gen=%u pid=%d: ordering module "
		      "refused it; SIGKILL", names[s], sl->gen, (int)sl->pid);
		kill(sl->pid, SIGKILL);
		close(sl->sock);
		sl->sock = -1;
		return start_failed(sl);
	}
	logf_("worker-started %s gen=%u pid=%d", names[s], sl->gen,
	      (int)sl->pid);
	if (exec_err) {
		/* It exits with status 127; the usual failure and restart
		 * follow. Say why, once per attempt, and on stderr once. */
		logf_("worker-exec-failed %s gen=%u: cannot run worker program "
		      "%s: %s", names[s], sl->gen, worker, strerror(exec_err));
		if (!exec_warned) {
			fprintf(stderr, "hub: cannot run worker program %s: %s "
				"(build it: make -C src/sensord sensord; or "
				"pass -w); retrying with backoff, see %s\n",
				worker, strerror(exec_err), log_path);
			exec_warned = 1;
		}
	}
	return 0;
}

/*
 * Restart failed workers (roadmap J1). Called once per loop pass, never
 * during shutdown. For each failed sensor, in order:
 *   1. the old process must be reaped first: it still holds the GPIO
 *      line, so a replacement started earlier could not get it. If it has
 *      not exited REAP_NS after failing, SIGKILL it (once).
 *   2. schedule the restart: 0.5 s after a worker that ran 60 s or more
 *      (or the first time), otherwise double the last delay, up to 30 s.
 *   3. when due, start the next gen. The sensor stays unknown in the
 *      classifier until that worker's INITIAL reading.
 */
static void supervise(const char *worker, const char *p_ms)
{
	uint64_t now = mono_now();

	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		struct slot *sl = &slots[s];
		uint32_t old_gen = sl->gen;

		if (!sl->failed)
			continue;
		if (sl->pid > 0) {
			if (!sl->reap_killed && now - sl->failed_at >= REAP_NS) {
				logf_("worker %s gen=%u still running %llums "
				      "after failing; SIGKILL", names[s],
				      sl->gen, (unsigned long long)
				      ((now - sl->failed_at) / 1000000ull));
				kill(sl->pid, SIGKILL);
				sl->reap_killed = 1;
			}
			continue;
		}
		if (sl->sock >= 0)
			continue; /* act_on_failures() closes it first */
		if (sl->restart_at == 0) {
			if (sl->backoff_ns == 0 ||
			    sl->failed_at - sl->started_ns >= BACKOFF_RESET_NS)
				sl->backoff_ns = BACKOFF_MIN_NS;
			else if ((sl->backoff_ns *= 2) > BACKOFF_MAX_NS)
				sl->backoff_ns = BACKOFF_MAX_NS;
			sl->restart_at = now + sl->backoff_ns;
			logf_("restart-scheduled %s after gen=%u backoff=%llums",
			      names[s], sl->gen, (unsigned long long)
			      (sl->backoff_ns / 1000000ull));
			continue;
		}
		if (now < sl->restart_at)
			continue;
		sl->restarts++;
		if (start_worker((enum cls_sensor)s, worker, p_ms) == 0)
			logf_("restarted %s gen=%u->%u pid=%d restarts=%u",
			      names[s], old_gen, sl->gen, (int)sl->pid,
			      sl->restarts);
	}
}

/* ---- health reports (roadmap J2) ---- */

/*
 * RSS and CPU time of one process, as text for the log ("?" if it cannot
 * be read). A worker may exit, or be a zombie not yet reaped, while this
 * runs: then the files are gone or have no VmRSS line, and we print "?".
 */
static void proc_usage(pid_t pid, char *rss, size_t rss_sz, char *cpu,
		       size_t cpu_sz)
{
	char path[64], buf[1024];
	unsigned long kb, ut, st;
	const char *p;
	FILE *f;

	snprintf(rss, rss_sz, "?");
	snprintf(cpu, cpu_sz, "?");
	snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
	if ((f = fopen(path, "re"))) {
		while (fgets(buf, sizeof(buf), f)) {
			if (sscanf(buf, "VmRSS: %lu kB", &kb) == 1) {
				snprintf(rss, rss_sz, "%lu", kb);
				break;
			}
		}
		fclose(f);
	}
	/* stat: "pid (comm) state ppid ...": comm may hold spaces or ')',
	 * so start after the LAST ')'. utime and stime are fields 14, 15. */
	snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
	if ((f = fopen(path, "re"))) {
		if (fgets(buf, sizeof(buf), f) && (p = strrchr(buf, ')')) &&
		    sscanf(p + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u"
			   " %lu %lu", &ut, &st) == 2) {
			long hz = sysconf(_SC_CLK_TCK);

			if (hz > 0)
				snprintf(cpu, cpu_sz, "%lu",
					 (ut + st) * 1000ul / (unsigned long)hz);
		}
		fclose(f);
	}
}

/* Free space (bytes available to us) on the log's file system, or -1. */
static int64_t disk_free(void)
{
	struct statvfs v;

	if (statvfs(log_dir(), &v) < 0)
		return -1;
	return (int64_t)((uint64_t)v.f_bavail * v.f_frsize);
}

static void health_report(void)
{
	uint64_t now = mono_now();
	char rss[24], cpu[24], disk[24];
	unsigned up = 0, restarts = 0;
	int64_t free_b = disk_free();

	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		up += slots[s].pid > 0 && !slots[s].failed;
		restarts += slots[s].restarts;
	}
	proc_usage(getpid(), rss, sizeof(rss), cpu, sizeof(cpu));
	if (free_b < 0)
		snprintf(disk, sizeof(disk), "?");
	else
		snprintf(disk, sizeof(disk), "%lld",
			 (long long)(free_b / 1000000));
	logf_("health hub uptime=%llus rss=%skB cpu=%sms disk_free=%sMB "
	      "workers_up=%u/%d restarts_total=%u episodes=%llu human=%llu pet=%llu brief=%llu "
	      "uncertain=%llu degraded=%llu applied=%llu timing_faults=%llu "
	      "invalidations=%llu discarded=%llu failures=%llu overflows=%llu",
	      (unsigned long long)((now - t_start) / 1000000000ull), rss, cpu,
	      disk, up, CLS_NUM_SENSORS, restarts,
	      (unsigned long long)o.n.episodes,
	      (unsigned long long)ep_by_class[CLS_HUMAN_SIZED],
	      (unsigned long long)ep_by_class[CLS_PET_SIZED],
	      (unsigned long long)ep_by_class[CLS_BRIEF],
	      (unsigned long long)ep_by_class[CLS_UNCERTAIN],
	      (unsigned long long)ep_degraded,
	      (unsigned long long)o.n.applied,
	      (unsigned long long)o.n.timing_faults,
	      (unsigned long long)o.n.invalidations,
	      (unsigned long long)o.n.discarded,
	      (unsigned long long)o.n.failures,
	      (unsigned long long)o.n.overflows);
	if (free_b >= 0 && (uint64_t)free_b < low_disk_bytes)
		logf_("low-disk %lldMB free for %s, below the %lluMB warning "
		      "level; the hub never deletes logs: move or delete old "
		      "%s.N files by hand", (long long)(free_b / 1000000),
		      log_path, (unsigned long long)(low_disk_bytes / 1000000),
		      log_path);
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		const struct slot *sl = &slots[s];
		char age[32];

		if (sl->pid > 0) {
			proc_usage(sl->pid, rss, sizeof(rss), cpu, sizeof(cpu));
		} else { /* no process: nothing to measure */
			snprintf(rss, sizeof(rss), "-");
			snprintf(cpu, sizeof(cpu), "-");
		}
		if (sl->progress_rx)
			snprintf(age, sizeof(age), "%llums",
				 (unsigned long long)((now - sl->progress_rx) /
						      1000000ull));
		else
			snprintf(age, sizeof(age), "none");
		logf_("health %s %s gen=%u pid=%d restart_count=%u "
		      "progress_age=%s rss=%skB cpu=%sms readings=%llu "
		      "edges=%llu lost=%llu resyncs=%llu", names[s],
		      sl->pid > 0 && !sl->failed ? "up" : "down", sl->gen,
		      (int)sl->pid, sl->restarts, age, rss, cpu,
		      (unsigned long long)sl->readings_rx,
		      (unsigned long long)(sl->edges_base + sl->progress.edges),
		      (unsigned long long)(sl->lost_base + sl->progress.lost),
		      (unsigned long long)(sl->resyncs_base +
					   sl->progress.resyncs));
	}
}

/* Log one received reading with its original timestamp. */
static void log_reading(enum cls_sensor s, const struct dm_msg *m,
			uint64_t rx)
{
	if (m->type != DM_READING || m->sensor != s ||
	    m->gen != slots[s].gen)
		return; /* the ordering module reports anything odd */
	slots[s].readings_rx++;
	logf_("reading %s gen=%u seq=%u %s %s t=%llu.%09llu "
	      "rx=%llu.%09llu", names[s], m->gen, m->seq,
	      kind_word(m->kind), state_word(s, m->state),
	      SEC(m->t_event_ns), SEC(rx));
}

/* Read every queued message from one worker. */
static void drain(enum cls_sensor s)
{
	struct slot *sl = &slots[s];

	while (sl->sock >= 0 && !sl->failed) {
		unsigned char buf[2 * sizeof(struct dm_msg)];
		struct dm_msg m;
		ssize_t n = recv(sl->sock, buf, sizeof(buf), MSG_DONTWAIT);
		uint64_t rx = mono_now();

		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			return;
		if (n <= 0) { /* EOF (worker closed or died) or error */
			close(sl->sock);
			sl->sock = -1;
			ord_worker_exited(&o, s, sl->gen);
			return;
		}
		if (n != (ssize_t)sizeof(m)) {
			/* Not a dm_msg. Hand the ordering module a message
			 * with an invalid version, so its protocol-error
			 * policy (drop the worker) applies unchanged. */
			logf_("malformed %s gen=%u: %zd-byte message", names[s],
			      sl->gen, n);
			memset(&m, 0, sizeof(m));
			m.gen = sl->gen;
		} else {
			memcpy(&m, buf, sizeof(m));
			if (m.type == DM_HELLO && m.gen == sl->gen &&
			    (m.pid != (uint32_t)sl->pid || m.gpio != gpios[s])) {
				/* Not the process or line the hub started:
				 * the ordering module's protocol-error
				 * policy (drop the worker) applies. */
				logf_("hello-mismatch %s gen=%u: pid=%u gpio=%u, "
				      "expected pid=%d gpio=%u", names[s],
				      sl->gen, m.pid, m.gpio, (int)sl->pid,
				      gpios[s]);
				m.version = 0;
			}
			log_reading(s, &m, rx);
			if (m.type == DM_PROGRESS && m.sensor == s &&
			    m.gen == sl->gen) {
				sl->progress = m; /* counters only, for J2 */
				sl->progress_rx = rx;
			}
		}
		ord_message(&o, s, &m, rx);
		act_on_failures();
	}
}

/* Collect every exited worker. Returns how many are still running. */
static int reap(void)
{
	int running = 0, status;
	pid_t pid;

	while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
		for (int s = 0; s < CLS_NUM_SENSORS; s++) {
			if (slots[s].pid != pid)
				continue;
			if (WIFEXITED(status))
				logf_("worker-exit %s gen=%u pid=%d status=%d",
				      names[s], slots[s].gen, (int)pid,
				      WEXITSTATUS(status));
			else
				logf_("worker-exit %s gen=%u pid=%d signal=%d",
				      names[s], slots[s].gen, (int)pid,
				      WTERMSIG(status));
			slots[s].pid = 0;
			drain((enum cls_sensor)s); /* anything left, then EOF */
			ord_worker_exited(&o, s, slots[s].gen);
			act_on_failures();
		}
	}
	for (int s = 0; s < CLS_NUM_SENSORS; s++)
		running += slots[s].pid > 0;
	return running;
}

/* One pass: wait for messages, drain, apply timeouts, reap. */
static int step(void)
{
	struct pollfd pfd[CLS_NUM_SENSORS];
	int running;

	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		pfd[s].fd = slots[s].sock; /* -1 is ignored by poll */
		pfd[s].events = POLLIN;
		pfd[s].revents = 0;
	}
	if (poll(pfd, CLS_NUM_SENSORS, LOOP_MS) < 0 && errno != EINTR)
		logf_("poll: %s", strerror(errno));
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		if (pfd[s].revents)
			drain((enum cls_sensor)s);
	}
	running = reap();
	ord_check(&o, mono_now()); /* after every socket was drained */
	act_on_failures();
	sync_log();
	return running;
}

static void usage(const char *prog)
{
	fprintf(stderr, "usage: %s [-w worker] [-l logfile] [-P ms] "
		"[-R secs] [-S KiB] [-F MB]\n", prog);
}

/* A whole decimal number in [lo, hi] (digits only); 0 if not. */
static unsigned long parse_range(const char *arg, unsigned long lo,
				 unsigned long hi)
{
	char *end;
	unsigned long v;

	if (*arg < '0' || *arg > '9')
		return 0;
	errno = 0;
	v = strtoul(arg, &end, 10);
	return errno || *end || v < lo || v > hi ? 0 : v;
}

int main(int argc, char **argv)
{
	const char *worker = "../sensord/sensord";
	char p_ms[24] = "200"; /* fits any unsigned long */
	unsigned report_s = REPORT_DEFAULT_S;
	unsigned long v, limit_kib = LOG_LIMIT_DEFAULT_KIB;
	unsigned long low_mb = LOW_DISK_DEFAULT_MB;
	struct stat st;
	struct cls_config ccfg;
	struct ord_config ocfg;
	struct sigaction sa;
	uint64_t deadline, next_report;
	int opt;

	while ((opt = getopt(argc, argv, "w:l:P:R:S:F:")) != -1) {
		switch (opt) {
		case 'w': worker = optarg; break;
		case 'l': log_path = optarg; break;
		case 'P':
			if (!(v = parse_range(optarg, 1, P_MAX_MS))) {
				fprintf(stderr, "hub: -P must be 1-%u ms (at most "
					"half the 3000 ms stall timeout)\n",
					P_MAX_MS);
				return 2;
			}
			snprintf(p_ms, sizeof(p_ms), "%lu", v);
			break;
		case 'R':
			if (!(v = parse_range(optarg, 1, REPORT_MAX_S))) {
				fprintf(stderr, "hub: -R must be 1-%u seconds\n",
					REPORT_MAX_S);
				return 2;
			}
			report_s = (unsigned)v;
			break;
		case 'S':
			if (!(v = parse_range(optarg, 1, LOG_LIMIT_MAX_KIB))) {
				fprintf(stderr, "hub: -S must be 1-%u KiB\n",
					LOG_LIMIT_MAX_KIB);
				return 2;
			}
			limit_kib = v;
			break;
		case 'F': /* 0 is allowed: never warn */
			if (strcmp(optarg, "0") != 0 &&
			    !(v = parse_range(optarg, 1, LOW_DISK_MAX_MB))) {
				fprintf(stderr, "hub: -F must be 0-%u MB\n",
					LOW_DISK_MAX_MB);
				return 2;
			}
			low_mb = strcmp(optarg, "0") == 0 ? 0 : v;
			break;
		default: usage(argv[0]); return 2;
		}
	}
	if (optind != argc) {
		usage(argv[0]);
		return 2;
	}
	log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC,
		      0600);
	if (log_fd < 0) {
		fprintf(stderr, "hub: open %s: %s\n", log_path,
			strerror(errno));
		return 1;
	}
	log_size = fstat(log_fd, &st) == 0 ? (uint64_t)st.st_size : 0;
	log_limit = (uint64_t)limit_kib * 1024u;
	low_disk_bytes = (uint64_t)low_mb * 1000000u;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	cls_default_config(&ccfg);
	ord_default_config(&ocfg);
	ord_init(&o, &ccfg, &ocfg, on_order, NULL);
	for (int s = 0; s < CLS_NUM_SENSORS; s++)
		slots[s].sock = -1;

	t_start = mono_now();
	logf_("hub start pid=%d worker=%s progress=%sms health=%us "
	      "log_limit=%luKiB low_disk=%luMB (classifier thresholds "
	      "uncalibrated)", (int)getpid(), worker, p_ms, report_s,
	      limit_kib, low_mb);
	for (int s = 0; s < CLS_NUM_SENSORS; s++)
		start_worker((enum cls_sensor)s, worker, p_ms);
	sync_log();
	/* first report soon, so even a short run shows one */
	next_report = t_start + (report_s * 1000000000ull < FIRST_REPORT_NS ?
				 report_s * 1000000000ull : FIRST_REPORT_NS);

	while (!stop_requested) {
		step();
		if (!stop_requested)
			supervise(worker, p_ms);
		for (int s = 0; s < CLS_NUM_SENSORS; s++)
			flush_repeats((enum cls_sensor)s, mono_now(), 0);
		if (!stop_requested && mono_now() >= next_report) {
			health_report();
			/* from now, not from the due time: no burst of
			 * reports after a long stall */
			next_report = mono_now() + report_s * 1000000000ull;
		}
		sync_log();
	}

	health_report(); /* state just before shutdown, workers still up */
	logf_("hub stopping: SIGTERM to workers");
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		if (slots[s].pid > 0)
			kill(slots[s].pid, SIGTERM);
		else if (slots[s].failed)
			logf_("restart of %s cancelled: hub stopping",
			      names[s]);
	}
	deadline = mono_now() + SHUTDOWN_NS;
	while (step() > 0) {
		if (mono_now() >= deadline) {
			for (int s = 0; s < CLS_NUM_SENSORS; s++) {
				if (slots[s].pid > 0) {
					logf_("worker %s did not stop; SIGKILL",
					      names[s]);
					kill(slots[s].pid, SIGKILL);
				}
			}
			deadline = UINT64_MAX;
		}
	}
	for (int s = 0; s < CLS_NUM_SENSORS; s++) {
		if (slots[s].sock >= 0)
			close(slots[s].sock);
		slots[s].sock = -1;
	}
	ord_check(&o, mono_now()); /* every worker down: finish in order */
	for (int s = 0; s < CLS_NUM_SENSORS; s++)
		flush_repeats((enum cls_sensor)s, mono_now(), 1);
	logf_("hub stop: episodes=%llu readings_applied=%llu "
	      "timing_faults=%llu invalidations=%llu discarded=%llu "
	      "worker_stops_and_failures=%llu restarts=%u",
	      (unsigned long long)o.n.episodes,
	      (unsigned long long)o.n.applied,
	      (unsigned long long)o.n.timing_faults,
	      (unsigned long long)o.n.invalidations,
	      (unsigned long long)o.n.discarded,
	      (unsigned long long)o.n.failures,
	      slots[0].restarts + slots[1].restarts + slots[2].restarts);
	sync_log();
	close(log_fd);
	return log_broken ? 1 : 0;
}
