#pragma once

#include "audio-internal.h"

enum { VS_WASAPI_BUFFER_100NS = 800000 }; /* 80 ms */

struct vs_wasapi_clock {
	uint64_t origin_ns, origin_frame;
};

/* QPC gives the first sample's time in 100 ns units. Device positions
 * remove per-packet jitter and preserve actual gaps. On a cold start,
 * WASAPI can pause after a few packets and resume with consecutive
 * positions and no discontinuity flag. Re-anchor if those clocks diverge
 * by more than the entire capture buffer. */
static inline uint64_t vs_wasapi_timestamp(struct vs_wasapi_clock *clock,
					  uint64_t position, uint64_t qpc, bool discontinuity)
{
	uint64_t measured = qpc * 100;
	if (clock->origin_ns && position >= clock->origin_frame && !discontinuity) {
		uint64_t elapsed = position - clock->origin_frame;
		uint64_t predicted = clock->origin_ns + elapsed / RATE * 1000000000ULL +
				     elapsed % RATE * 1000000000ULL / RATE;
		uint64_t delta = measured > predicted ? measured - predicted : predicted - measured;
		if (delta <= VS_WASAPI_BUFFER_100NS * 100ULL)
			return predicted;
	}
	clock->origin_ns = measured;
	clock->origin_frame = position;
	return measured;
}
