/*
 * recv.c - sensord-recv: run ONE sensor worker and print what it sends.
 *
 *   sensord-recv [-b worker] [-P ms] <beam_lo|beam_hi|door>
 *
 * A bench and diagnostic tool, not the hub: no supervision, restart, or
 * logging to disk. It starts the worker the way the hub will (socket on
 * fd 3), prints every message, and passes each one through the hub's
 * ordering module (src/hub/order.c) so a protocol error or timing fault
 * is shown at once. Ctrl+C (or SIGTERM) asks the worker to stop; the
 * worker's BYE and exit status are printed.
 *
 * Exit status 0 only if the worker exited 0 and the ordering module saw
 * no protocol error.
 */
#define _POSIX_C_SOURCE 200809L

#include "order.h"
#include "testhub.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t stop_requested;
static int protocol_errors;

static void on_signal(int signo)
{
	(void)signo;
	stop_requested = 1;
}

/* Print what the ordering module concludes, except routine records. */
static void show(void *ctx, const struct ord_out *out)
{
	(void)ctx;
	switch (out->type) {
	case ORD_OUT_TIMING_FAULT:
		printf("  order: TIMING FAULT t=%llu promise=%llu "
		       "classifier=%llu affects_results=%d\n",
		       (unsigned long long)out->u.fault.t_event_ns,
		       (unsigned long long)out->u.fault.promise_ns,
		       (unsigned long long)out->u.fault.cls_ns,
		       out->u.fault.affects_results);
		break;
	case ORD_OUT_WORKER_FAILED:
		if (out->u.failed.reason == ORD_R_PROTOCOL)
			protocol_errors++;
		printf("  order: worker %s (%s)\n",
		       out->u.failed.reason == ORD_R_BYE ? "stopped" : "failed",
		       ord_reason_name(out->u.failed.reason));
		break;
	case ORD_OUT_DISCARDED:
		printf("  order: discarded seq=%u (%s)\n",
		       out->u.discarded.seq,
		       ord_reason_name(out->u.discarded.reason));
		break;
	default:
		break;
	}
}

int main(int argc, char **argv)
{
	const char *bin = "./sensord", *p_ms = "200";
	int opt, s = -1, status = 0, forwarded = 0;
	struct th_worker w;
	struct cls_config ccfg;
	struct ord_config ocfg;
	static struct ord o;
	struct sigaction sa;

	while ((opt = getopt(argc, argv, "b:P:")) != -1) {
		switch (opt) {
		case 'b': bin = optarg; break;
		case 'P': p_ms = optarg; break;
		default: goto usage;
		}
	}
	if (argc - optind != 1)
		goto usage;
	for (unsigned i = 0; i < 3; i++) {
		if (strcmp(argv[optind], th_sensor_name(i)) == 0)
			s = (int)i;
	}
	if (s < 0)
		goto usage;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	cls_default_config(&ccfg);
	ord_default_config(&ocfg);
	ord_init(&o, &ccfg, &ocfg, show, NULL);
	{
		char *args[] = { (char *)bin, "-P", (char *)p_ms,
				 argv[optind], "1", NULL };

		if (th_spawn(&w, bin, args, NULL, 0, 0) < 0) {
			perror("sensord-recv: spawn");
			return 1;
		}
	}
	ord_worker_started(&o, (enum cls_sensor)s, 1, w.t_fork);
	printf("sensord-recv: started %s for %s (pid %d). Ctrl+C to stop.\n",
	       bin, argv[optind], (int)w.pid);
	fflush(stdout);

	for (;;) {
		struct dm_msg m;
		uint64_t rx;
		char line[256];
		int r;

		if (stop_requested && !forwarded) {
			kill(w.pid, SIGTERM);
			forwarded = 1;
		}
		r = th_recv(&w, 200, &m, &rx);
		if (r < 0)
			break; /* worker closed its end */
		if (r == 0)
			continue;
		th_format(&m, rx, line, sizeof(line));
		printf("%s\n", line);
		ord_message(&o, (enum cls_sensor)s, &m, rx);
		fflush(stdout);
	}
	if (th_wait(&w, 3000, &status) < 0) {
		printf("sensord-recv: worker did not exit; killing it\n");
		th_cleanup(&w);
		return 1;
	}
	th_cleanup(&w);
	if (WIFEXITED(status))
		printf("sensord-recv: worker exit status %d\n",
		       WEXITSTATUS(status));
	else
		printf("sensord-recv: worker killed by signal %d\n",
		       WTERMSIG(status));
	return WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
	       protocol_errors == 0 ? 0 : 1;

usage:
	fprintf(stderr, "usage: %s [-b worker] [-P ms] "
		"<beam_lo|beam_hi|door>\n", argv[0]);
	return 2;
}
