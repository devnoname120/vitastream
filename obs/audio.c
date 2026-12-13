#include "audio-internal.h"
#include <util/platform.h>
#include <string.h>

void vs_audio_push(struct vs_audio *a, const void *pcm, enum audio_format format,
		   unsigned frames, uint64_t start)
{
	if (start < VS_AUDIO_DELAY_NS)
		return;
	start -= VS_AUDIO_DELAY_NS;
	for (unsigned i = 0; i < frames; i += FRAMES) {
		unsigned w = atomic_load_explicit(&a->written, memory_order_relaxed);
		if (w - atomic_load_explicit(&a->read, memory_order_acquire) >= BLOCKS) {
			a->overruns++;
			break;
		}
		struct block *block = &a->queue[w % BLOCKS];
		block->timestamp = start + (uint64_t)i * 1000000000 / RATE;
		block->frames = frames - i < FRAMES ? frames - i : FRAMES;
		if (!pcm) {
			memset(block->pcm, 0, block->frames * sizeof(block->pcm[0]));
		} else if (format == AUDIO_FORMAT_16BIT) {
			const int16_t *samples = pcm;
			for (unsigned j = 0; j < block->frames; j++) {
				block->pcm[j][0] = samples[2 * (i + j)] / 32768.0f;
				block->pcm[j][1] = samples[2 * (i + j) + 1] / 32768.0f;
			}
		} else {
			memcpy(block->pcm, (const float *)pcm + 2 * i,
			       block->frames * sizeof(block->pcm[0]));
		}
		atomic_store_explicit(&a->written, w + 1, memory_order_release);
	}
}

/* On a cold open the HAL can deliver around 270 ms of buffers, pause
 * for 700-850 ms, then resume on a new clock. Wait for a continuous
 * third of a second before starting the video clock. Bound the wait so
 * denied microphone access or disconnection cannot block video. */
void vs_audio_prime(struct vs_audio *a, bool (*running)(void *), void *context)
{
	const uint64_t deadline = os_gettime_ns() + 1800000000ULL;
	uint64_t next = 0;
	unsigned frames = 0;
	while (running(context) && os_gettime_ns() < deadline) {
		unsigned r = atomic_load_explicit(&a->read, memory_order_relaxed);
		if (r == atomic_load_explicit(&a->written, memory_order_acquire)) {
			if (a->input && !vs_input_poll(a))
				break;
			os_sleep_ms(5);
			continue;
		}
		const struct block *b = &a->queue[r % BLOCKS];
		if (b->timestamp > next + 1000000 || b->timestamp + 1000000 < next)
			frames = 0;
		frames += b->frames;
		next = b->timestamp + (uint64_t)b->frames * 1000000000 / RATE;
		atomic_store_explicit(&a->read, r + 1, memory_order_release);
		if (frames >= RATE / 3)
			break;
	}
}

bool vs_audio_pump(struct vs_audio *a, obs_source_t *source, uint64_t epoch, uint64_t first_video)
{
	if (a->input && !vs_input_poll(a))
		return false;
	unsigned end = atomic_load_explicit(&a->written, memory_order_acquire);
	unsigned r = atomic_load_explicit(&a->read, memory_order_relaxed);
	while (r != end) {
		struct block *block = &a->queue[r % BLOCKS];
		/* Discard preroll, including callbacks for an old device clock
		 * while CoreAudio is starting. The first video frame anchors OBS. */
		uint64_t skip = 0;
		if (block->timestamp < first_video) {
			uint64_t gap = first_video - block->timestamp;
			skip = gap > 1000000000 ? block->frames :
				(gap * RATE + 999999999) / 1000000000;
		}
		if (skip >= block->frames) {
			atomic_store_explicit(&a->read, ++r, memory_order_release);
			continue;
		}
		struct obs_source_audio audio = {
			.data = {(const uint8_t *)(block->pcm + skip)},
			.frames = block->frames - skip,
			.speakers = SPEAKERS_STEREO,
			.format = AUDIO_FORMAT_FLOAT,
			.samples_per_sec = RATE,
			.timestamp = block->timestamp + skip * 1000000000 / RATE - epoch
		};
		obs_source_output_audio(source, &audio);
		atomic_store_explicit(&a->read, ++r, memory_order_release);
	}
	return true;
}

struct vs_audio *vs_audio_start(struct libusb_device *device)
{
	struct vs_audio *a = bzalloc(sizeof(*a));
	atomic_init(&a->read, 0);
	atomic_init(&a->written, 0);
	a->input = vs_input_open(a, device);
	if (!a->input) {
		bfree(a);
		return NULL;
	}
	return a;
}

void vs_audio_stop(struct vs_audio *a)
{
	if (!a)
		return;
	vs_input_close(a->input);
	if (a->overruns)
		blog(LOG_WARNING, "[VitaStream] %u audio queue overruns", a->overruns);
	bfree(a);
}
