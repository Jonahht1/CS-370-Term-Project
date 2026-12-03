/*
 * msg.h - the message every sensor worker sends to the hub (Mechanism E).
 *
 * Selected design, see DESIGN.md section 2. One fixed-size binary message
 * travels over one AF_UNIX SOCK_SEQPACKET socketpair per worker, so each
 * send is exactly one message. Both ends are built from this header on the
 * same Pi, so the struct is sent as-is in host byte order; the asserts
 * below pin its layout so a change cannot slip by unnoticed.
 *
 * Every message carries version, type, sensor, gen, seq, and safe_ns:
 *   sensor   enum cls_sensor (classifier.h): 0 beam_lo, 1 beam_hi, 2 door.
 *            Must match the sensor the hub started on that socket.
 *   gen      restart identity, assigned by the hub: 1 for the first
 *            worker of a sensor, +1 for each restart.
 *   seq      0 on HELLO, +1 on every message of one (sensor, gen).
 *   safe_ns  promise, EXCLUSIVE: every READING with t_event_ns < safe_ns
 *            was sent before this message. Never decreases. READING
 *            repeats the previous value; only PROGRESS advances it.
 *
 * Order a worker must follow: HELLO first, then READING kind INITIAL,
 * then any mix of READING (EDGE or RESYNC), PROGRESS, and ERROR. ERROR and
 * BYE may also come any time after HELLO. All times are CLOCK_MONOTONIC
 * nanoseconds; see DESIGN.md for what each timestamp means.
 */
#ifndef DM_MSG_H
#define DM_MSG_H

#include <stddef.h>
#include <stdint.h>

#define DM_VERSION 1u

enum dm_type {
	DM_HELLO = 1,    /* pid, gpio, debounce_us */
	DM_READING = 2,  /* t_event_ns, state, kind, line_seqno */
	DM_PROGRESS = 3, /* safe_ns advances; health counters */
	DM_ERROR = 4,    /* kind = error code, fatal */
	DM_BYE = 5,      /* orderly exit after SIGTERM */
};

enum dm_kind {
	DM_INITIAL = 1, /* level read at startup (t_event_ns = T2) */
	DM_EDGE = 2,    /* kernel edge event (original kernel timestamp) */
	DM_RESYNC = 3,  /* state after lost edges (often unknown) */
};

/* ERROR codes (sent in dm_msg.kind). */
enum dm_error {
	DM_ERR_GPIO_OPEN = 1,         /* fatal: chip could not be opened */
	DM_ERR_GPIO_REQUEST = 2,      /* fatal: line request refused (busy?) */
	DM_ERR_GPIO_READ = 3,         /* fatal: reading level or events failed */
	DM_ERR_STARTUP_UNSTABLE = 4,  /* not fatal: INITIAL sent as unknown */
	DM_ERR_EVENTS_LOST = 5,       /* not fatal: seqno gap or repeated edge */
};

struct dm_msg {
	uint16_t version;    /* DM_VERSION */
	uint8_t type;        /* enum dm_type */
	uint8_t sensor;      /* enum cls_sensor */
	uint32_t gen;
	uint32_t seq;
	uint8_t state;       /* READING: enum cls_state */
	uint8_t kind;        /* READING: enum dm_kind; ERROR: error code */
	uint8_t fatal;       /* ERROR: worker exits after sending it */
	uint8_t pad0;        /* always 0 */
	uint64_t t_event_ns; /* READING: when the new state took effect */
	uint64_t safe_ns;    /* see above */
	uint32_t line_seqno; /* READING: kernel per-line seqno (0 if none) */
	uint32_t pid;        /* HELLO */
	uint32_t gpio;       /* HELLO */
	uint32_t edges;      /* PROGRESS: edge events read so far */
	uint32_t readings;   /* PROGRESS: READINGs sent so far */
	uint32_t lost;       /* PROGRESS: edges lost (seqno gaps) so far */
	uint32_t resyncs;    /* PROGRESS: resyncs sent so far */
	uint32_t debounce_us; /* HELLO: kernel debounce requested */
};

_Static_assert(sizeof(struct dm_msg) == 64, "dm_msg must stay 64 bytes");
_Static_assert(offsetof(struct dm_msg, t_event_ns) == 16, "dm_msg layout");
_Static_assert(offsetof(struct dm_msg, safe_ns) == 24, "dm_msg layout");

#endif /* DM_MSG_H */
