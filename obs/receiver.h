#pragma once

#include <stdbool.h>
#include "obs_usb.h"

struct vs_receiver {
	void *context;
	bool (*running)(void *);
	void (*frame)(void *, const struct vs_stamp *, const uint8_t *);
	void (*service)(void *);
};

/* One streaming session, including draining USB callbacks on stop.
 * The frame bytes are valid until the frame callback returns. */
int vs_receive(const struct vs_receiver *receiver);
