#pragma once

#include "audio.h"
#include <stdatomic.h>

enum { RATE = 48000, FRAMES = 512, BLOCKS = 32 };

/* Delay through the Vita monitor, PCM ring and queued USB requests.
 * Measured with the retail pulse test on macOS. */
#define VS_AUDIO_DELAY_NS 50000000ULL

struct block {
	uint64_t timestamp;
	uint32_t frames;
	float pcm[FRAMES][2];
};

struct vs_audio {
	struct vs_input *input;
	atomic_uint written, read;
	unsigned overruns;
	struct block queue[BLOCKS];
};

/* All device operations run on the USB worker. Poll must never wait for
 * samples. CoreAudio instead pushes from its real-time callback. */
struct vs_input *vs_input_open(struct vs_audio *audio, struct libusb_device *device);
bool vs_input_poll(struct vs_audio *audio);
void vs_input_close(struct vs_input *input);

/* The timestamp of the first stereo frame uses the os_gettime_ns clock.
 * A null buffer denotes a silent packet. */
void vs_audio_push(struct vs_audio *audio, const void *pcm, enum audio_format format,
		   unsigned frames, uint64_t timestamp);
