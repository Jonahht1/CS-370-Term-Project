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

static pid_t worker_pid(const char *sensor)
{
	char key[64];
	const char *p;

	snprintf(key, sizeof(key), "worker-started %s gen=1 pid=", sensor);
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
		pids[s] = worker_pid(names[s]);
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
 * beam_hi's worker is killed. The hub logs the exit and the sensor as
 * unavailable, keeps running, and keeps classifying with the others:
 * the next episode is uncertain (degraded) because beam_hi is unknown.
 */
static void test_worker_exit_others_continue(void)
{
	pid_t hi;

	start_hub(sim_bin);
	CHECK(wait_for(" initial ", 3, 3000));
	hi = worker_pid("beam_hi");
	CHECK(hi > 0 && kill(hi, SIGKILL) == 0);
	CHECK(wait_for("worker-failed beam_hi gen=1 reason=exited", 1, 2000));
	CHECK(wait_for("worker-exit beam_hi gen=1", 1, 2000));
	CHECK(count(" signal=9") == 1);
	CHECK(wait_for("unavailable beam_hi gen=1", 1, 2000));

	inject(0, now_ns(), 0);
	msleep(100);
	inject(0, now_ns(), 1);
	CHECK(wait_for("episode #1 uncertain", 1, 4000));
	CHECK(count(" DEGRADED ") == 1);
	CHECK(kill(hub_pid, 0) == 0); /* hub still running */
	CHECK(stop_hub() == 0);
	CHECK(count("worker-stopped ") == 2); /* the two still running */
	CHECK(gone(worker_pid("beam_lo")) && gone(worker_pid("door")));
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
	CHECK(count("kill=yes") == 3);
	CHECK(stop_hub() == 0);
}

/* The worker program cannot start: exits are logged; hub stops cleanly. */
static void test_start_failure(void)
{
	start_hub("/nonexistent/sensord");
	CHECK(wait_for(" status=127", 3, 3000));
	CHECK(wait_for("worker-failed ", 3, 3000));
	CHECK(stop_hub() == 0);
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
		{ "worker exits while the others continue",
		  test_worker_exit_others_continue },
		{ "malformed message drops the worker", test_malformed_message },
		{ "worker program fails to start", test_start_failure },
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
