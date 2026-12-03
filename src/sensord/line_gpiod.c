/*
 * line_gpiod.c - the real line.h implementation (libgpiod v2).
 *
 * Requests only the one line given, with the bias and debounce from its
 * sensor_def (the same settings tools/sensortest uses), both edges, and
 * kernel CLOCK_MONOTONIC timestamps.
 */
#define _POSIX_C_SOURCE 200809L

#include "line.h"
#include "msg.h"

#include <gpiod.h>
#include <poll.h>
#include <stdlib.h>

#define CHIP_PATH "/dev/gpiochip0" /* pinctrl-rp1 on the Pi 5 */
#define LINE_EVENT_BUF 16           /* events read per call, at most */

/*
 * Kernel event queue size for the request. Our request; what the kernel
 * actually grants is not verified. An overflow shows up as a seqno gap.
 */
#define KERNEL_EVENT_QUEUE 64

struct line {
	struct gpiod_chip *chip;
	struct gpiod_line_request *req;
	struct gpiod_edge_event_buffer *buf;
	unsigned int offset;
};

struct line *line_open(const struct sensor_def *s, const char *consumer,
		       int *code)
{
	struct line *l = calloc(1, sizeof(*l));
	struct gpiod_line_settings *settings = NULL;
	struct gpiod_line_config *line_cfg = NULL;
	struct gpiod_request_config *req_cfg = NULL;

	*code = DM_ERR_GPIO_REQUEST;
	if (!l)
		return NULL;
	l->offset = s->gpio;
	l->chip = gpiod_chip_open(CHIP_PATH);
	if (!l->chip) {
		*code = DM_ERR_GPIO_OPEN;
		goto fail;
	}
	settings = gpiod_line_settings_new();
	line_cfg = gpiod_line_config_new();
	req_cfg = gpiod_request_config_new();
	l->buf = gpiod_edge_event_buffer_new(LINE_EVENT_BUF);
	if (!settings || !line_cfg || !req_cfg || !l->buf)
		goto fail;
	if (gpiod_line_settings_set_direction(settings,
					      GPIOD_LINE_DIRECTION_INPUT) ||
	    gpiod_line_settings_set_edge_detection(settings,
						   GPIOD_LINE_EDGE_BOTH) ||
	    gpiod_line_settings_set_event_clock(settings,
						GPIOD_LINE_CLOCK_MONOTONIC) ||
	    gpiod_line_settings_set_bias(settings,
					 s->pull_up ? GPIOD_LINE_BIAS_PULL_UP :
						      GPIOD_LINE_BIAS_DISABLED))
		goto fail;
	gpiod_line_settings_set_debounce_period_us(settings, s->debounce_us);
	if (gpiod_line_config_add_line_settings(line_cfg, &l->offset, 1,
						settings))
		goto fail;
	gpiod_request_config_set_consumer(req_cfg, consumer);
	gpiod_request_config_set_event_buffer_size(req_cfg, KERNEL_EVENT_QUEUE);
	l->req = gpiod_chip_request_lines(l->chip, req_cfg, line_cfg);
	if (!l->req)
		goto fail;
	gpiod_request_config_free(req_cfg);
	gpiod_line_config_free(line_cfg);
	gpiod_line_settings_free(settings);
	return l;

fail:
	if (req_cfg)
		gpiod_request_config_free(req_cfg);
	if (line_cfg)
		gpiod_line_config_free(line_cfg);
	if (settings)
		gpiod_line_settings_free(settings);
	line_close(l);
	return NULL;
}

int line_fd(const struct line *l)
{
	return gpiod_line_request_get_fd(l->req);
}

int line_get_value(struct line *l)
{
	enum gpiod_line_value v = gpiod_line_request_get_value(l->req,
							       l->offset);

	if (v == GPIOD_LINE_VALUE_ERROR)
		return -1;
	return v == GPIOD_LINE_VALUE_ACTIVE;
}

int line_read_events(struct line *l, struct line_event *ev, int max)
{
	struct pollfd pfd = { .fd = line_fd(l), .events = POLLIN };
	int pr, n;

	if (max > LINE_EVENT_BUF)
		max = LINE_EVENT_BUF;
	if (max <= 0)
		return 0;
	pr = poll(&pfd, 1, 0); /* the gpiod read would block if empty */
	if (pr < 0)
		return -1;
	if (pr == 0)
		return 0;
	if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
		return -1;
	n = gpiod_line_request_read_edge_events(l->req, l->buf, (size_t)max);
	if (n < 0)
		return -1;
	for (int i = 0; i < n; i++) {
		struct gpiod_edge_event *e =
			gpiod_edge_event_buffer_get_event(l->buf,
							  (unsigned long)i);

		ev[i].ts_ns = gpiod_edge_event_get_timestamp_ns(e);
		ev[i].seqno = gpiod_edge_event_get_line_seqno(e);
		ev[i].rising = gpiod_edge_event_get_event_type(e) ==
			       GPIOD_EDGE_EVENT_RISING_EDGE;
	}
	return n;
}

void line_close(struct line *l)
{
	if (!l)
		return;
	if (l->buf)
		gpiod_edge_event_buffer_free(l->buf);
	if (l->req)
		gpiod_line_request_release(l->req);
	if (l->chip)
		gpiod_chip_close(l->chip);
	free(l);
}
