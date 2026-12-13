#pragma once

#include <stdbool.h>
#include "obs_usb.h"

/* Use the actual mode from the console, even if a host request failed. */
static inline uint64_t vs_video_period(uint32_t vblank)
{
	return (vblank & VS_TIMING_60) ? 1000000000ULL / 60 : 1000000000ULL * 1001 / 60000;
}

static inline unsigned vs_wire_mode(unsigned selection)
{
	/* Keep the native transfer for 720p and upscale only after assembly. */
	return (selection & VS_SIZE_MASK) == VS_720 ?
		(selection & VS_OVERDRIVE) | VS_HALF | VS_NATIVE : selection;
}

static inline uint64_t vs_frame_duration(uint32_t vblank, unsigned scans, bool half)
{
	if (!half)
		return scans * vs_video_period(vblank);
	/* Floor at the selected frame period, as libobs does. */
	uint64_t period = (vblank & VS_TIMING_60) ? 1000000000ULL / 30 : 1001000000000ULL / 30000;
	return (scans / 2) * period + (scans & 1) * vs_video_period(vblank);
}

struct libusb_device;

struct vs_receiver {
	void *context;
	bool (*running)(void *);
	void (*frame)(void *, const struct vs_stamp *, const uint8_t *);
	void (*service)(void *, struct libusb_device *);
	unsigned mode;
	bool (*configure)(void *, unsigned wire_mode);
	unsigned (*outputs)(void *);
};

/* One streaming session, including draining USB callbacks on stop.
 * The frame bytes are valid until the frame callback returns. */
int vs_receive(const struct vs_receiver *receiver);
