/*
 * test_hub.c - tests of the real hub process with SIMULATED workers.
 *
 * SIMULATED: the hub runs `sensord-sim` workers (sensord.c linked with
 * the fake line). Each fake line reads edge records from a FIFO in a temp
 * directory ($SENSORD_FAKE_DIR/<sensor>.fifo) that this harness writes,
 * stamped with this process's CLOCK_MONOTONIC. No GPIO is touched, and
 * the classifier thresholds are the uncalibrated defaults. What is real:
 * the hub process, its sockets, fork/exec, signals, reaping, the ordering
 * module, the classifier, and the log file. Checks read the hub's log.
 *
 *   test_hub <path to hub> <path to sensord-sim>
 */
#define _GNU_SOURCE /* mkdtemp */

#include "../sensord/sensord_fake.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MS(x) ((uint64_t)(x) * 1000000ull)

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

static const char *hub_bin, *sim_bin;
static const char *report_s = "3600"; /* -R for the hub under test */
static const char *limit_kib = "16384"; /* -S for the hub under test */
static const char *low_mb = "200";      /* -F for the hub under test */
static char dir[64], log_path[128];
static int fifo[3] = { -1, -1, -1 };
static pid_t hub_pid;
static const char *const names[3] = { "beam_lo", "beam_hi", "door" };

static uint64_t now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void msleep(int ms)
{
	struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };

	nanosleep(&ts, NULL);
}

/* Whole log as a string (static buffer; the logs here are small). */
static const char *read_log(void)
{
	static char buf[1 << 16];
	int fd = open(log_path, O_RDONLY);
	ssize_t n = fd < 0 ? 0 : read(fd, buf, sizeof(buf) - 1);

	if (fd >= 0)
		close(fd);
	buf[n > 0 ? n : 0] = '\0';
	return buf;
}

static int count(const char *text)
{
	int n = 0;

	for (const char *p = read_log(); (p = strstr(p, text)); p++)
		n++;
	return n;
}

/* Wait until `text` appears at least n times in the log. */
static int wait_for(const char *text, int n, int timeout_ms)
{
	for (int t = 0; t < timeout_ms; t += 20) {
		if (count(text) >= n)
			return 1;
		msleep(20);
	}
	fprintf(stderr, "  (waited for %d x '%s')\n", n, text);
	return 0;
}

static pid_t worker_pid(const char *sensor, int gen)
{
	char key[64];
	const char *p;

	snprintf(key, sizeof(key), "worker-started %s gen=%d pid=", sensor,
		 gen);
	p = strstr(read_log(), key);
	return p ? (pid_t)atoi(p + strlen(key)) : 0;
}

static void inject(int s, uint64_t ts, int rising)
{
	struct fake_event fe;

	memset(&fe, 0, sizeof(fe));
	fe.ts_ns = ts;
	fe.rising = (uint8_t)rising;
	CHECK(write(fifo[s], &fe, sizeof(fe)) == (ssize_t)sizeof(fe));
}

/* Fresh FIFOs and log, then start the hub with `worker`. */
static void start_hub(const char *worker)
{
	char fpath[128];

	for (int s = 0; s < 3; s++) {
		snprintf(fpath, sizeof(fpath), "%s/%s.fifo", dir, names[s]);
		unlink(fpath);
		CHECK(mkfifo(fpath, 0600) == 0);
		/* O_RDWR: we hold a writer, so the worker never sees EOF. */
		fifo[s] = open(fpath, O_RDWR | O_CLOEXEC);
		CHECK(fifo[s] >= 0);
	}
	unlink(log_path);
	hub_pid = fork();
	if (hub_pid == 0) {
		execl(hub_bin, hub_bin, "-w", worker, "-l", log_path, "-P", "50",
		      "-R", report_s, "-S", limit_kib, "-F", low_mb,
		      (char *)NULL);
		_exit(127);
	}
	CHECK(hub_pid > 0);
}

/* SIGTERM the hub; return its exit status (or -1 if it hangs). */
static int stop_hub(void)
{
	int status;

	kill(hub_pid, SIGTERM);
	for (int t = 0; t < 8000; t += 10) {
		if (waitpid(hub_pid, &status, WNOHANG) == hub_pid) {
			for (int s = 0; s < 3; s++)
				close(fifo[s]);
			return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
		}
		msleep(10);
	}
	kill(hub_pid, SIGKILL);
	waitpid(hub_pid, &status, 0);
	return -1;
}

static int gone(pid_t pid)
{
	return pid > 0 && kill(pid, 0) < 0 && errno == ESRCH;
}

/* ---- tests ---- */

/*
 * All three workers report to one hub. A synthetic pass blocking both
 * beams together is logged reading by reading (original timestamps) and
 * classified human-sized with the door open. SIGTERM then stops every
 * worker with BYE; all are reaped and none is left running.
 */
static void test_flow_classification_shutdown(void)
{
	char want[128];
	uint64_t t1;
	pid_t pids[3];

	start_hub(sim_bin);
	CHECK(wait_for(" initial ", 3, 3000));
	for (int s = 0; s < 3; s++)
		pids[s] = worker_pid(names[s], 1);
	t1 = now_ns();
	inject(0, t1, 0);              /* beam_lo blocked */
	inject(1, now_ns(), 0);        /* beam_hi blocked */
	msleep(150);
	inject(0, now_ns(), 1);        /* clear */
	inject(1, now_ns(), 1);
	CHECK(wait_for("episode #1 human-sized door=open", 1, 4000));
	snprintf(want, sizeof(want), " edge blocked t=%llu.%09llu ", (unsigned long long)(t1 / 1000000000ull),
		 (unsigned long long)(t1 % 1000000000ull));
	CHECK(count(want) == 1); /* original timestamp, exactly */
	CHECK(count("reading beam_hi gen=1 seq=") >= 3);

	CHECK(stop_hub() == 0);
	CHECK(count("worker-stopped ") == 3);
	CHECK(count(" reason=bye ") == 3);
	CHECK(count(" status=0") == 3);
	CHECK(count("hub stop: episodes=1 ") == 1);
	CHECK(count("worker-failed") == 0);
	for (int s = 0; s < 3; s++)
		CHECK(gone(pids[s]));
}

/*
 * beam_hi's worker is killed (kill -9). The hub logs the exit and the
 * sensor as unavailable and keeps classifying with the others: a pass in
 * the gap is uncertain (degraded) because beam_hi is unknown. After the
 * 0.5 s backoff a gen 2 worker with a new pid replaces it and reports an
 * INITIAL reading; a both-beam pass after that is human-sized and not
 * degraded. beam_lo and door keep their gen 1 workers throughout.
 */
static void test_worker_exit_others_continue(void)
{
	pid_t lo, hi, door, hi2;

	start_hub(sim_bin);
	CHECK(wait_for(" initial ", 3, 3000));
	lo = worker_pid("beam_lo", 1);
	hi = worker_pid("beam_hi", 1);
	door = worker_pid("door", 1);
	CHECK(hi > 0 && kill(hi, SIGKILL) == 0);
	CHECK(wait_for("worker-failed beam_hi gen=1 reason=exited", 1, 2000));
	CHECK(wait_for("unavailable beam_hi gen=1", 1, 2000));

	/* in the gap: lower beam only, while beam_hi is unknown */
	inject(0, now_ns(), 0);
	msleep(100);
	inject(0, now_ns(), 1);

	CHECK(wait_for("worker-exit beam_hi gen=1", 1, 2000));
	CHECK(count(" signal=9") == 1);
	CHECK(wait_for("restart-scheduled beam_hi after gen=1 backoff=500ms",
		       1, 2000));
	CHECK(wait_for("restarted beam_hi gen=1->2 ", 1, 3000));
	hi2 = worker_pid("beam_hi", 2);
	CHECK(hi2 > 0 && hi2 != hi);
	CHECK(wait_for("reading beam_hi gen=2 ", 1, 3000));
	CHECK(count(" initial ") == 4); /* 3 at startup + the replacement */
	CHECK(wait_for("episode #1 uncertain", 1, 4000));
	CHECK(count(" DEGRADED ") == 1);

	/* after recovery: both beams together */
	inject(0, now_ns(), 0);
	inject(1, now_ns(), 0);
	msleep(150);
	inject(0, now_ns(), 1);
	inject(1, now_ns(), 1);
	CHECK(wait_for("episode #2 human-sized door=open", 1, 4000));
	CHECK(count(" DEGRADED ") == 1); /* only the gap episode */

	CHECK(count("worker-failed beam_lo") == 0);
	CHECK(count("worker-failed door") == 0);
	CHECK(count("worker-started beam_lo ") == 1);
	CHECK(count("worker-started door ") == 1);
	CHECK(kill(hub_pid, 0) == 0); /* hub still running */
	CHECK(stop_hub() == 0);
	CHECK(count("worker-stopped ") == 3); /* incl. the replacement */
	CHECK(count(" restarts=1") == 2); /* restarted line + hub stop */
	CHECK(gone(lo) && gone(door) && gone(hi2));
}

/*
 * The door worker stops sending (SIGSTOP, so PROGRESS stops). After the
 * 3 s stall timeout the hub kills it (SIGKILL works on a stopped
 * process), reaps it, and starts a gen 2 worker that reports again.
 */
static void test_stalled_worker(void)
{
	pid_t door;

	start_hub(sim_bin);
	CHECK(wait_for(" initial ", 3, 3000));
	door = worker_pid("door", 1);
	CHECK(door > 0 && kill(door, SIGSTOP) == 0);
	CHECK(wait_for("worker-failed door gen=1 reason=stall", 1, 5000));
	CHECK(wait_for("worker-exit door gen=1", 1, 2000));
	CHECK(count(" signal=9") == 1);
	CHECK(wait_for("restarted door gen=1->2 ", 1, 3000));
	CHECK(wait_for("reading door gen=2 ", 1, 3000));
	CHECK(gone(door));
	CHECK(count("worker-failed beam_") == 0);
	CHECK(stop_hub() == 0);
	CHECK(count("worker-stopped ") == 3);
}

/* A worker sending a non-message is dropped (SIGKILL) and reaped. */
static void test_malformed_message(void)
{
	char script[128];
	FILE *f;

	snprintf(script, sizeof(script), "%s/bad-worker.sh", dir);
	f = fopen(script, "w");
	CHECK(f != NULL);
	if (!f)
		return;
	fputs("#!/bin/sh\nprintf garbage >&3\nexec sleep 30\n", f);
	fclose(f);
	chmod(script, 0700);
	start_hub(script);
	CHECK(wait_for("malformed ", 3, 3000));
	CHECK(wait_for("reason=protocol", 3, 3000));
	CHECK(wait_for(" signal=9", 3, 3000));
	/* each dropped worker is replaced (and misbehaves again) */
	CHECK(wait_for("restarted beam_lo gen=1->2 ", 1, 3000));
	CHECK(stop_hub() == 0);
	/* once stopped the log is final: every malformed worker, from any
	 * gen, was dropped with SIGKILL */
	CHECK(count("kill=yes") >= 3);
	CHECK(count("kill=yes") == count("malformed "));
}

static int after_stopping(const char *text);

/* Copy of the last log line containing `text` ("" if none). */
static const char *last_line(const char *text)
{
	static char line[1024];
	const char *log = read_log(), *p, *hit = NULL;
	size_t n;

	for (p = log; (p = strstr(p, text)); p++)
		hit = p;
	line[0] = '\0';
	if (!hit)
		return line;
	while (hit > log && hit[-1] != '\n')
		hit--;
	n = strcspn(hit, "\n");
	if (n >= sizeof(line))
		n = sizeof(line) - 1;
	memcpy(line, hit, n);
	line[n] = '\0';
	return line;
}

/*
 * Health reports (J2) every second. After one SYNTHETIC both-beam pass the
 * hub line counts exactly one human-sized episode and each beam line
 * counts its 3 readings (INITIAL + blocked + clear) and the worker's 2
 * edges. After beam_hi's worker is killed and replaced, a later report
 * shows it up again with gen 2, the new pid, and restart_count=1. Every
 * live process has a real RSS and CPU time (no "?").
 */
static void test_health_reports(void)
{
	char want[96];
	const char *l;
	pid_t lo, hi2;
	int n;

	report_s = "1";
	start_hub(sim_bin);
	CHECK(wait_for(" initial ", 3, 3000));
	CHECK(count("health=1s") == 1); /* interval in the start line */
	inject(0, now_ns(), 0);
	inject(1, now_ns(), 0);
	msleep(150);
	inject(0, now_ns(), 1);
	inject(1, now_ns(), 1);
	CHECK(wait_for("episode #1 human-sized", 1, 4000));
	n = count("health hub ");
	CHECK(wait_for("health hub ", n + 1, 3000)); /* a report after it */
	CHECK(count("health hub ") >= 2);

	l = last_line("health hub ");
	CHECK(strstr(l, " workers_up=3/3 ") != NULL);
	CHECK(strstr(l, " episodes=1 human=1 pet=0 brief=0 uncertain=0 "
		     "degraded=0 ") != NULL);
	CHECK(strstr(l, " restarts_total=0 ") != NULL);
	CHECK(strstr(l, "rss=?") == NULL && strstr(l, "cpu=?") == NULL);
	lo = worker_pid("beam_lo", 1);
	snprintf(want, sizeof(want), "health beam_lo up gen=1 pid=%d ",
		 (int)lo);
	l = last_line("health beam_lo ");
	CHECK(strstr(l, want) != NULL);
	CHECK(strstr(l, " readings=3 edges=2 lost=0 resyncs=0") != NULL);
	CHECK(strstr(l, "rss=?") == NULL && strstr(l, "progress_age=none")
	      == NULL);
	l = last_line("health beam_hi ");
	CHECK(strstr(l, " readings=3 edges=2 lost=0 resyncs=0") != NULL);

	/* restart: the report follows the new worker */
	CHECK(kill(worker_pid("beam_hi", 1), SIGKILL) == 0);
	CHECK(wait_for("reading beam_hi gen=2 ", 1, 4000));
	hi2 = worker_pid("beam_hi", 2);
	n = count("health hub ");
	CHECK(wait_for("health hub ", n + 1, 3000));
	snprintf(want, sizeof(want), "health beam_hi up gen=2 pid=%d "
		 "restart_count=1 ", (int)hi2);
	l = last_line("health beam_hi ");
	CHECK(strstr(l, want) != NULL);
	/* readings: gen 1's three + gen 2's INITIAL; edges stay 2 */
	CHECK(strstr(l, " readings=4 edges=2 ") != NULL);
	CHECK(strstr(last_line("health hub "), " restarts_total=1 ") != NULL);

	CHECK(stop_hub() == 0);
	/* one more report just before shutdown: the line right before
	 * "hub stopping" is its last line (door) */
	{
		const char *log = read_log(), *st = strstr(log, "hub stopping");
		const char *prev = st;

		while (prev && prev > log && prev[-1] != '\n')
			prev--; /* start of the "hub stopping" line */
		if (prev && prev > log)
			prev--; /* the '\n' ending the line before */
		while (prev && prev > log && prev[-1] != '\n')
			prev--; /* start of the line before */
		const char *body = st && prev ? strstr(prev, "] ") : NULL;

		CHECK(body && strncmp(body + 2, "health door ", 12) == 0);
	}
	CHECK(!after_stopping("health "));
	report_s = "3600";
}

/* Bad -R values are refused before anything starts. */
/* Run the hub with one bad option value; it must exit 2 before starting
 * anything, with one line on stderr naming the option. */
static void refuses(const char *opt, const char *val)
{
	char errpath[128], msg[256] = "";
	int status, fd;
	pid_t p;
	ssize_t n;

	snprintf(errpath, sizeof(errpath), "%s/stderr.txt", dir);
	unlink(log_path);
	p = fork();
	if (p == 0) {
		int e = open(errpath, O_WRONLY | O_CREAT | O_TRUNC, 0600);

		dup2(e, 2);
		execl(hub_bin, hub_bin, "-w", sim_bin, "-l", log_path, opt, val,
		      (char *)NULL);
		_exit(127);
	}
	CHECK(p > 0 && waitpid(p, &status, 0) == p);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 2);
	fd = open(errpath, O_RDONLY);
	n = fd < 0 ? 0 : read(fd, msg, sizeof(msg) - 1);
	if (fd >= 0)
		close(fd);
	msg[n > 0 ? n : 0] = '\0';
	CHECK(strncmp(msg, "hub: ", 5) == 0 && strstr(msg, opt) != NULL &&
	      strchr(msg, '\n') == msg + strlen(msg) - 1); /* one line */
	CHECK(access(log_path, F_OK) != 0); /* nothing started, no log */
	unlink(errpath);
}

static void test_bad_report_interval(void)
{
	const char *bad[] = { "0", "3601", "abc", "5x", "" };

	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		refuses("-R", bad[i]);
}

/* J3: a bad -P used to reach every worker, which then exited with status
 * 2; now the hub refuses it. 1501+ is refused because the workers would
 * be declared stalled (3 s) between progress messages. */
static void test_bad_progress_interval(void)
{
	const char *bad[] = { "0", "1501", "60000", "abc", "5x", "+5", " 5",
			      "-1", "" };

	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		refuses("-P", bad[i]);
	refuses("-S", "0");
	refuses("-S", "1048577");
	refuses("-F", "1048577");
	refuses("-F", "abc");
}

/* One lost-edge report on beam_lo: blocked, clear, then clear again (the
 * opposite edge is "missing"), in ONE write so the worker reads them in
 * one batch. The RESYNC that follows is stamped at the clear edge just
 * before it, which the worker has not promised past yet. (A repeat right
 * after a quiet period would be stamped at an older edge, behind the
 * promise: a timing fault that drops the worker; see DESIGN.md J3.) */
static void lost_edge_burst(void)
{
	struct fake_event fe[3];
	uint64_t t = now_ns();

	memset(fe, 0, sizeof(fe));
	for (int i = 0; i < 3; i++) {
		fe[i].ts_ns = t + (uint64_t)i * 1000;
		fe[i].rising = i > 0;
	}
	CHECK(write(fifo[0], fe, sizeof(fe)) == (ssize_t)sizeof(fe));
}

/*
 * J3: a non-fatal ERROR repeated within 1 s is logged once in full, then
 * counted. SIMULATED: 10 bursts on beam_lo, each making the worker report
 * lost events (code 5). Expected: one full line, then one "repeated 9 more
 * times" line about 1 s later; after that window the next one is logged
 * in full again. The counts must add up to the worker's own lost-edge
 * total in the final health report.
 */
static void test_repeated_errors(void)
{
	const char *full = "worker-error beam_lo gen=1 code=5: GPIO17 edge "
			   "events lost";

	start_hub(sim_bin);
	CHECK(wait_for(" initial ", 3, 3000));
	for (int i = 0; i < 10; i++) {
		lost_edge_burst();
		msleep(20);
	}
	CHECK(wait_for(full, 1, 3000));
	CHECK(wait_for("worker-error beam_lo gen=1 code=5 repeated 9 more "
		       "times in the last ", 1, 3000));
	CHECK(count(full) == 1);
	msleep(300); /* window closed: the next one is logged in full */
	lost_edge_burst();
	CHECK(wait_for(full, 2, 3000));
	CHECK(stop_hub() == 0);
	CHECK(count(" more times in the last ") == 1);
	CHECK(strstr(last_line("health beam_lo "), " lost=11 ") != NULL);
	CHECK(count("worker-failed beam_lo") == 0); /* not fatal */
	CHECK(count("timing-fault ") == 0);
}

/* J3: free space is in every hub report, and below -F a low-disk line
 * says so (never deleting anything). -F 1048576 (1 TB) forces it. */
static void test_low_disk(void)
{
	const char *l;

	report_s = "1";
	low_mb = "1048576";
	start_hub(sim_bin);
	CHECK(wait_for("low-disk ", 1, 4000));
	CHECK(stop_hub() == 0);
	report_s = "3600";
	low_mb = "200";
	l = last_line("health hub ");
	CHECK(strstr(l, " disk_free=") != NULL &&
	      strstr(l, " disk_free=?") == NULL);
	CHECK(strstr(last_line("low-disk "), "below the 1048576MB warning "
		     "level; the hub never deletes logs") != NULL);
	CHECK(count("low-disk ") == count("health hub ")); /* each report */
}

/* J3: a busy GPIO line is logged with its meaning, not just code=2.
 * SIMULATED: SENSORD_FAKE_FAIL=open makes line_open() fail as if busy. */
static void test_busy_line(void)
{
	setenv("SENSORD_FAKE_FAIL", "open", 1);
	start_hub(sim_bin);
	CHECK(wait_for("worker-error beam_lo gen=1 code=2 fatal: GPIO17 line "
		       "request refused: line busy", 1, 3000));
	CHECK(wait_for("worker-error beam_hi gen=1 code=2 fatal: GPIO22 line "
		       "request refused: line busy", 1, 3000));
	CHECK(wait_for("worker-error door gen=1 code=2 fatal: GPIO27 line "
		       "request refused: line busy", 1, 3000));
	CHECK(wait_for("reason=fatal-error", 3, 3000));
	CHECK(stop_hub() == 0);
	unsetenv("SENSORD_FAKE_FAIL");
	/* every worker-error line names its meaning */
	CHECK(count("worker-error ") == count(" line request refused: "));
}

/* J3: a HELLO from a process other than the one the hub started (here a
 * shell that runs the worker as its child instead of exec'ing it) is a
 * protocol error: logged with both pids, and the worker is dropped. */
static void test_hello_mismatch(void)
{
	char script[128], want[96];
	FILE *f;

	snprintf(script, sizeof(script), "%s/wrap-worker.sh", dir);
	f = fopen(script, "w");
	CHECK(f != NULL);
	if (!f)
		return;
	fprintf(f, "#!/bin/sh\n%s \"$@\"\n", sim_bin); /* no exec */
	fclose(f);
	chmod(script, 0700);
	start_hub(script);
	CHECK(wait_for("hello-mismatch ", 3, 3000));
	CHECK(wait_for("reason=protocol", 3, 3000));
	snprintf(want, sizeof(want), "hello-mismatch beam_lo gen=1: pid=");
	CHECK(count(want) == 1);
	snprintf(want, sizeof(want), "gpio=17, expected pid=%d gpio=17",
		 (int)worker_pid("beam_lo", 1));
	CHECK(count(want) == 1);
	CHECK(stop_hub() == 0);
	CHECK(count(" initial ") == 0); /* dropped at HELLO, before INITIAL */
	unlink(script);
}

/* Read a whole file into a malloc'd string (NULL if missing). */
static char *slurp(const char *path, off_t *size)
{
	struct stat st;
	char *buf;
	int fd = open(path, O_RDONLY);

	if (fd < 0)
		return NULL;
	if (fstat(fd, &st) < 0 || !(buf = malloc((size_t)st.st_size + 1))) {
		close(fd);
		return NULL;
	}
	if (read(fd, buf, (size_t)st.st_size) != st.st_size)
		st.st_size = 0;
	buf[st.st_size] = '\0';
	*size = st.st_size;
	close(fd);
	return buf;
}

/* "[mono S.N]" of a log line, as nanoseconds. */
static uint64_t line_mono(const char *line)
{
	unsigned long long sec, ns;
	const char *p = strstr(line, "[mono ");

	return p && sscanf(p, "[mono %llu.%llu]", &sec, &ns) == 2 ?
		sec * 1000000000ull + ns : 0;
}

/*
 * J3 log retention: with -S 2 (2 KiB) and a report every second the log
 * rotates several times. The rotated files and the live log, read in
 * order, must hold every line exactly once and in order: each health
 * report complete (no line lost at a boundary), timestamps never going
 * back, no line repeated, each file within the limit (plus at most one
 * line), every file 0600, and each new file starting with a line naming
 * the one before it.
 */
static void test_log_rotation(void)
{
	char path[160], want[200];
	char *all = NULL;
	size_t all_len = 0;
	int files = 0, reports = 0, sensor_lines = 0, dup = 0, back = 0;
	uint64_t last = 0;

	report_s = "1";
	limit_kib = "2";
	start_hub(sim_bin);
	CHECK(wait_for(" initial ", 3, 3000));
	for (int i = 0; i < 4; i++) { /* a few readings and an episode */
		inject(0, now_ns(), 0);
		msleep(60);
		inject(0, now_ns(), 1);
		msleep(60);
	}
	msleep(5500);
	CHECK(stop_hub() == 0);
	report_s = "3600";
	limit_kib = "16384";

	for (int k = 1;; k++) { /* rotated files, then the live log */
		struct stat st;
		off_t size = 0;
		char *text;

		snprintf(path, sizeof(path), "%s.%d", log_path, k);
		if (stat(path, &st) < 0) {
			snprintf(path, sizeof(path), "%s", log_path);
			if (stat(path, &st) < 0)
				break;
			k = -1; /* last one */
		}
		files++;
		CHECK((st.st_mode & 0777) == 0600);
		CHECK(st.st_size <= 2048);
		text = slurp(path, &size);
		CHECK(text != NULL);
		if (!text)
			break;
		if (files > 1) { /* first line names the previous file */
			snprintf(want, sizeof(want), "log-continued from %s.%d ",
				 log_path, files - 1);
			CHECK(strstr(text, want) != NULL &&
			      strstr(text, want) < strchr(text, '\n'));
		}
		all = realloc(all, all_len + (size_t)size + 1);
		memcpy(all + all_len, text, (size_t)size + 1);
		all_len += (size_t)size;
		free(text);
		if (k < 0)
			break;
		unlink(path);
	}
	CHECK(files >= 3);
	CHECK(all != NULL);
	if (!all)
		return;
	CHECK(strncmp(strchr(all, ']') + 2, "hub start ", 10) == 0);
	for (char *l = all, *nl; *l; l = nl + 1) {
		if (!(nl = strchr(l, '\n')))
			break;
		*nl = '\0';
		reports += strstr(l, "] health hub ") != NULL;
		sensor_lines += strstr(l, "] health beam_lo ") != NULL ||
				strstr(l, "] health beam_hi ") != NULL ||
				strstr(l, "] health door ") != NULL;
		back += line_mono(l) < last;
		last = line_mono(l);
		/* a repeated line would repeat its timestamp too */
		if (nl > l && strstr(all, l) != l)
			dup++;
		if (!nl[1])
			CHECK(strstr(l, "] hub stop: ") != NULL); /* last line */
		*nl = '\n';
	}
	CHECK(reports >= 5);
	CHECK(sensor_lines == 3 * reports);
	CHECK(back == 0);
	CHECK(dup == 0);
	CHECK(strstr(all, "] reading beam_lo gen=1 seq=") != NULL);
	{
		int readings = 0;

		for (const char *p = all; (p = strstr(p, "] reading beam_lo "));
		     p++)
			readings++;
		CHECK(readings == 1 + 8); /* initial + 8 injected edges */
	}
	free(all);
}

/* Whether `text` appears in the log after the "hub stopping" line. */
static int after_stopping(const char *text)
{
	const char *p = strstr(read_log(), "hub stopping");

	return p && strstr(p, text) != NULL;
}

/*
 * The worker program cannot start: every exit is logged, and the hub
 * retries with growing delays (0.5 s, 1 s, 2 s) instead of a tight loop.
 * SIGTERM during the 2 s wait starts nothing new and the hub stops
 * cleanly.
 */
static void test_start_failure(void)
{
	start_hub("/nonexistent/sensord");
	CHECK(wait_for(" status=127", 3, 3000));
	/* J3: the reason, not just status 127 */
	CHECK(count("worker-exec-failed beam_lo gen=1: cannot run worker "
		    "program /nonexistent/sensord: No such file or directory")
	      == 1);
	CHECK(wait_for("worker-failed ", 3, 3000));
	CHECK(wait_for("restart-scheduled beam_lo after gen=3 backoff=2000ms",
		       1, 6000));
	CHECK(count("restart-scheduled beam_lo after gen=1 backoff=500ms")
	      == 1);
	CHECK(count("restart-scheduled beam_lo after gen=2 backoff=1000ms")
	      == 1);
	CHECK(count("worker-started beam_lo ") == 3); /* no tight loop */
	CHECK(stop_hub() == 0); /* inside the 2 s wait */
	CHECK(count("restart of beam_lo cancelled: hub stopping") == 1);
	CHECK(count("worker-exec-failed ") == count(" status=127"));
	CHECK(!after_stopping("worker-started "));
	CHECK(count("hub stop:") == 1);
}

int main(int argc, char **argv)
{
	struct {
		const char *name;
		void (*fn)(void);
	} tests[] = {
		{ "combined flow, classification, clean shutdown",
		  test_flow_classification_shutdown },
		{ "worker killed, replaced while the others continue",
		  test_worker_exit_others_continue },
		{ "stalled worker killed and replaced", test_stalled_worker },
		{ "malformed message drops the worker", test_malformed_message },
		{ "worker program fails to start", test_start_failure },
		{ "health reports: counts, restart, final report",
		  test_health_reports },
		{ "bad -R value refused", test_bad_report_interval },
		{ "bad -P and -S values refused", test_bad_progress_interval },
		{ "busy GPIO line named in the log", test_busy_line },
		{ "repeated errors logged once, then counted",
		  test_repeated_errors },
		{ "free disk space reported, low-disk warning", test_low_disk },
		{ "HELLO from the wrong process dropped", test_hello_mismatch },
		{ "log rotation keeps every line once, in order",
		  test_log_rotation },
	};

	if (argc != 3) {
		fprintf(stderr, "usage: %s <hub> <sensord-sim>\n", argv[0]);
		return 2;
	}
	hub_bin = argv[1];
	sim_bin = argv[2];
	snprintf(dir, sizeof(dir), "/tmp/test_hub.XXXXXX");
	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 2;
	}
	snprintf(log_path, sizeof(log_path), "%s/hub.log", dir);
	setenv("SENSORD_FAKE_DIR", dir, 1);
	setenv("SENSORD_FAKE_LEVEL", "1", 1); /* beams clear, door open */
	signal(SIGPIPE, SIG_IGN);

	for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int before = failures;

		tests[i].fn();
		printf("%s  SIMULATED  %s\n",
		       failures == before ? "ok  " : "FAIL", tests[i].name);
		if (failures != before)
			fputs(read_log(), stderr);
		fflush(stdout);
	}
	for (int s = 0; s < 3; s++) {
		char p[128];

		snprintf(p, sizeof(p), "%s/%s.fifo", dir, names[s]);
		unlink(p);
	}
	{
		char p[128];

		snprintf(p, sizeof(p), "%s/bad-worker.sh", dir);
		unlink(p);
	}
	unlink(log_path);
	rmdir(dir);
	printf("%d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
