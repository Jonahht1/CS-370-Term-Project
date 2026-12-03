/*
 * testhub.c - see testhub.h. Test and diagnostic support only.
 */
#define _GNU_SOURCE /* pipe2 */

#include "testhub.h"
#include "sensord_fake.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

uint64_t th_now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Put fd at number `to` in the child, without close-on-exec. */
static int move_fd(int fd, int to)
{
	if (fd == to)
		return fcntl(fd, F_SETFD, 0);
	return dup2(fd, to) < 0 ? -1 : 0;
}

int th_spawn(struct th_worker *w, const char *bin, char *const args[],
	     char *const env[], int fake, int sndbuf)
{
	int sv[2], ev[2] = { -1, -1 };

	memset(w, 0, sizeof(*w));
	w->sock = w->evfd = -1;
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0)
		return -1;
	if (fake && pipe2(ev, O_CLOEXEC) < 0) {
		close(sv[0]);
		close(sv[1]);
		return -1;
	}
	if (sndbuf > 0)
		setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &sndbuf,
			   sizeof(sndbuf));
	w->t_fork = th_now();
	w->pid = fork();
	if (w->pid < 0)
		return -1;
	if (w->pid == 0) {
		/* Child: fd 3 = worker end, fd 4 = fake events. Every other
		 * descriptor we made is close-on-exec. */
		if (fake && ev[0] == 3) {
			int t = dup(ev[0]); /* get it out of fd 3's way */

			if (t < 0)
				_exit(127);
			ev[0] = t;
		}
		if (move_fd(sv[1], 3) < 0 || (fake && move_fd(ev[0], 4) < 0))
			_exit(127);
		for (int i = 0; env && env[i]; i++)
			putenv(env[i]);
		execv(bin, args);
		_exit(127);
	}
	close(sv[1]);
	if (fake)
		close(ev[0]);
	w->sock = sv[0];
	w->evfd = ev[1];
	return 0;
}

int th_recv(struct th_worker *w, int timeout_ms, struct dm_msg *m,
	    uint64_t *rx_ns)
{
	struct pollfd p = { .fd = w->sock, .events = POLLIN };
	ssize_t n;
	int pr;

	if (w->sock < 0)
		return -1;
	do {
		pr = poll(&p, 1, timeout_ms);
	} while (pr < 0 && errno == EINTR);
	if (pr < 0)
		return -1;
	if (pr == 0)
		return 0;
	n = recv(w->sock, m, sizeof(*m), 0);
	if (rx_ns)
		*rx_ns = th_now();
	return n == (ssize_t)sizeof(*m) ? 1 : -1;
}

int th_inject(struct th_worker *w, uint64_t ts_ns, int rising,
	      uint32_t seqno)
{
	struct fake_event fe;

	memset(&fe, 0, sizeof(fe));
	fe.ts_ns = ts_ns;
	fe.seqno = seqno;
	fe.rising = (uint8_t)(rising != 0);
	return write(w->evfd, &fe, sizeof(fe)) == (ssize_t)sizeof(fe) ? 0 : -1;
}

int th_wait(struct th_worker *w, int timeout_ms, int *status)
{
	struct timespec tick = { 0, 5000000 }; /* 5 ms */

	for (int waited = 0; waited <= timeout_ms; waited += 5) {
		pid_t r = waitpid(w->pid, status, WNOHANG);

		if (r == w->pid) {
			w->pid = 0;
			return 0;
		}
		if (r < 0)
			return -1;
		nanosleep(&tick, NULL);
	}
	return -1;
}

void th_close_sock(struct th_worker *w)
{
	if (w->sock >= 0)
		close(w->sock);
	w->sock = -1;
}

void th_cleanup(struct th_worker *w)
{
	int status;

	if (w->pid > 0) {
		kill(w->pid, SIGKILL);
		waitpid(w->pid, &status, 0);
		w->pid = 0;
	}
	th_close_sock(w);
	if (w->evfd >= 0)
		close(w->evfd);
	w->evfd = -1;
}

const char *th_sensor_name(unsigned sensor)
{
	static const char *const names[] = { "beam_lo", "beam_hi", "door" };

	return sensor < 3 ? names[sensor] : "?";
}

/* Words for a reading's state, per sensor (beams vs door). */
static const char *state_word(const struct dm_msg *m)
{
	int door = m->sensor == 2;

	switch (m->state) {
	case 0: return door ? "closed" : "clear";   /* CLS_INACTIVE */
	case 1: return door ? "open" : "blocked";   /* CLS_ACTIVE */
	case 2: return "unknown";                   /* CLS_UNKNOWN */
	}
	return "?";
}

static const char *kind_word(uint8_t kind)
{
	switch (kind) {
	case DM_INITIAL: return "INITIAL";
	case DM_EDGE:    return "EDGE";
	case DM_RESYNC:  return "RESYNC";
	}
	return "?";
}

static const char *error_word(uint8_t code)
{
	switch (code) {
	case DM_ERR_GPIO_OPEN:        return "gpio-open";
	case DM_ERR_GPIO_REQUEST:     return "gpio-request";
	case DM_ERR_GPIO_READ:        return "gpio-read";
	case DM_ERR_STARTUP_UNSTABLE: return "startup-unstable";
	case DM_ERR_EVENTS_LOST:      return "events-lost";
	}
	return "?";
}

#define SEC(ns) (unsigned long long)((ns) / 1000000000ull), \
		(unsigned long long)((ns) % 1000000000ull)

void th_format(const struct dm_msg *m, uint64_t rx_ns, char *buf,
	       size_t size)
{
	int n = snprintf(buf, size, "[rx %llu.%09llu] %s gen=%u seq=%u ",
			 SEC(rx_ns), th_sensor_name(m->sensor), m->gen,
			 m->seq);

	if (n < 0 || (size_t)n >= size)
		return;
	buf += n;
	size -= (size_t)n;
	switch (m->type) {
	case DM_HELLO:
		snprintf(buf, size, "HELLO pid=%u gpio=%u debounce_us=%u",
			 m->pid, m->gpio, m->debounce_us);
		break;
	case DM_READING:
		snprintf(buf, size, "READING %-7s %-7s t=%llu.%09llu "
			 "line_seqno=%u", kind_word(m->kind), state_word(m),
			 SEC(m->t_event_ns), m->line_seqno);
		break;
	case DM_PROGRESS:
		snprintf(buf, size, "PROGRESS safe=%llu.%09llu edges=%u "
			 "readings=%u lost=%u resyncs=%u", SEC(m->safe_ns),
			 m->edges, m->readings, m->lost, m->resyncs);
		break;
	case DM_ERROR:
		snprintf(buf, size, "ERROR %s%s", error_word(m->kind),
			 m->fatal ? " (fatal)" : "");
		break;
	case DM_BYE:
		snprintf(buf, size, "BYE");
		break;
	default:
		snprintf(buf, size, "unknown type %u", m->type);
		break;
	}
}
