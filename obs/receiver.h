#pragma once

#include <stdbool.h>
#include "obs_usb.h"

/* Use the actual mode from the console, even if a host request failed. */
static inline uint64_t vs_video_period(uint32_t vblank)
{
	return (vblank & VS_TIMING_60) ? 1000000000ULL / 60 : 1000000000ULL * 1001 / 60000;
}

struct vs_receiver {
	void *context;
	bool (*running)(void *);
	void (*frame)(void *, const struct vs_stamp *, const uint8_t *);
	void (*service)(void *);
	bool request_60;
};

/* One streaming session, including draining USB callbacks on stop.
 * The frame bytes are valid until the frame callback returns. */
int vs_receive(const struct vs_receiver *receiver);
