#include "audio-internal.h"
#include <alsa/asoundlib.h>
#include <libusb.h>
#include <stdio.h>
#include <string.h>

enum { BUFFER_US = 80000 };

struct vs_input {
	snd_pcm_t *pcm;
	uint64_t next;
	unsigned remainder;
};

/* snd-usb-audio publishes the bus and device number of the physical USB
 * device. Card indices and names can both change after a reconnect. */
static int vita_card(struct libusb_device *device)
{
	char expected[16];
	snprintf(expected, sizeof(expected), "%03u/%03u\n",
		 libusb_get_bus_number(device), libusb_get_device_address(device));
	int card = -1;
	while (snd_card_next(&card) >= 0 && card >= 0) {
		char path[64];
		snprintf(path, sizeof(path), "/proc/asound/card%d/usbbus", card);
		FILE *file = fopen(path, "r");
		if (!file)
			continue;
		char id[16];
		bool match = fgets(id, sizeof(id), file) && !strcmp(id, expected);
		fclose(file);
		if (match)
			return card;
	}
	return -1;
}

struct vs_input *vs_input_open(struct vs_audio *audio, struct libusb_device *device)
{
	(void)audio;
	int card = vita_card(device);
	if (card < 0)
		return NULL;

	char name[32];
	snprintf(name, sizeof(name), "hw:%d,0", card);
	snd_pcm_t *pcm;
	if (snd_pcm_open(&pcm, name, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK) < 0)
		return NULL;

	snd_pcm_sw_params_t *sw;
	snd_pcm_sw_params_alloca(&sw);
	if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
			       2, RATE, 0, BUFFER_US) < 0 ||
	    snd_pcm_sw_params_current(pcm, sw) < 0 ||
	    snd_pcm_sw_params_set_tstamp_mode(pcm, sw, SND_PCM_TSTAMP_ENABLE) < 0 ||
	    snd_pcm_sw_params_set_tstamp_type(pcm, sw, SND_PCM_TSTAMP_TYPE_MONOTONIC) < 0 ||
	    snd_pcm_sw_params(pcm, sw) < 0 || snd_pcm_start(pcm) < 0) {
		snd_pcm_close(pcm);
		return NULL;
	}
	struct vs_input *in = bzalloc(sizeof(*in));
	in->pcm = pcm;
	return in;
}

bool vs_input_poll(struct vs_audio *audio)
{
	struct vs_input *in = audio->input;
	snd_pcm_status_t *state;
	snd_pcm_status_alloca(&state);
	if (snd_pcm_status(in->pcm, state) < 0)
		return false;
	if (snd_pcm_status_get_state(state) == SND_PCM_STATE_XRUN) {
		in->next = 0;
		return snd_pcm_prepare(in->pcm) >= 0 && snd_pcm_start(in->pcm) >= 0;
	}
	if (snd_pcm_status_get_state(state) != SND_PCM_STATE_RUNNING)
		return false;
	snd_pcm_uframes_t available = snd_pcm_status_get_avail(state);
	if (available < FRAMES)
		return true;

	/* ALSA reports the current capture position, not the oldest unread
	 * frame. Use the paired timestamp and fill level from one snapshot.
	 * Interpolate between USB packets to avoid timestamp jitter. */
	snd_htimestamp_t time;
	snd_pcm_status_get_htstamp(state, &time);
	uint64_t now = (uint64_t)time.tv_sec * 1000000000 + time.tv_nsec;
	uint64_t delay = (uint64_t)available * 1000000000 / RATE;
	if (now < delay)
		return false;
	uint64_t start = now - delay;
	/* The Vita sends exactly 48 frames per millisecond. USB passthrough
	 * can delay a group of packets by an entire ALSA period, even though
	 * no samples are missing. Follow the PCM count until an xrun or a
	 * discontinuity larger than the capture buffer (e.g. a cold open). */
	uint64_t delta = start > in->next ? start - in->next : in->next - start;
	if (!in->next || delta >= BUFFER_US * 1000ULL) {
		in->next = start;
		in->remainder = 0;
	}
	while (available >= FRAMES) {
		int16_t samples[FRAMES][2];
		snd_pcm_sframes_t n = snd_pcm_readi(in->pcm, samples, FRAMES);
		if (!n || n == -EAGAIN || n == -EPIPE)
			break;
		if (n < 0)
			return false;
		vs_audio_push(audio, samples, AUDIO_FORMAT_16BIT, n, in->next);
		uint64_t elapsed = (uint64_t)n * 1000000000 + in->remainder;
		in->next += elapsed / RATE;
		in->remainder = elapsed % RATE;
		available -= n;
	}
	return true;
}

void vs_input_close(struct vs_input *in)
{
	snd_pcm_close(in->pcm);
	bfree(in);
}
