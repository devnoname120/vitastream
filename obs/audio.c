#include "audio.h"
#include <CoreAudio/CoreAudio.h>
#include <CoreAudio/HostTime.h>
#include <stdatomic.h>
#include <util/platform.h>
#include <string.h>

/* The UAC stream on interface 3 has a stable UID even when a second
 * Vita is connected. Never fall back to the Mac's default microphone. */
static AudioDeviceID vita_input(void)
{
	CFStringRef uid = CFSTR("AppleUSBAudioEngine:SONY:vitastream:vitastream:3");
	AudioObjectPropertyAddress property = {
		kAudioHardwarePropertyTranslateUIDToDevice,
		kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
	};
	AudioDeviceID device = kAudioObjectUnknown;
	UInt32 size = sizeof(device);
	if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &property, sizeof(uid),
				       &uid, &size, &device) != noErr)
		return kAudioObjectUnknown;
	return device;
}

enum { RATE = 48000, FRAMES = 512, BLOCKS = 32 };

/* The HAL timestamp is for USB input on the Mac. The Vita's monitor,
 * PCM ring and queued isochronous requests have already delayed the mix.
 * Retail pulse tests against the rendered scan measured about 50 ms. */
#define VS_AUDIO_DELAY_NS 50000000ULL

struct block {
	uint64_t timestamp;
	uint32_t frames;
	float pcm[FRAMES][2];
};

struct vs_audio {
	AudioDeviceID device;
	AudioDeviceIOProcID proc;
	atomic_uint written, read;
	unsigned overruns;
	struct block queue[BLOCKS];
};

/* The CoreAudio I/O thread only copies into preallocated storage. Avoid
 * locks, allocation, logging and calls into the OBS mixer on this thread. */
static OSStatus input(AudioDeviceID device, const AudioTimeStamp *now,
		      const AudioBufferList *data, const AudioTimeStamp *time,
		      AudioBufferList *out, const AudioTimeStamp *out_time, void *context)
{
	(void)device;
	(void)now;
	(void)out;
	(void)out_time;
	struct vs_audio *a = context;
	if (!(time->mFlags & kAudioTimeStampHostTimeValid) || data->mNumberBuffers != 1)
		return noErr;
	const AudioBuffer *b = &data->mBuffers[0];
	if (!b->mData || b->mNumberChannels != 2)
		return noErr;

	/* CoreAudio host time and os_gettime_ns() both use mach_absolute_time.
	 * Keep the first sample's timestamp independent of USB callback jitter. */
	uint64_t start = AudioConvertHostTimeToNanos(time->mHostTime);
	if (start < VS_AUDIO_DELAY_NS)
		return noErr;
	start -= VS_AUDIO_DELAY_NS;
	const float (*pcm)[2] = b->mData;
	unsigned frames = b->mDataByteSize / sizeof(*pcm);
	for (unsigned i = 0; i < frames; i += FRAMES) {
		unsigned w = atomic_load_explicit(&a->written, memory_order_relaxed);
		if (w - atomic_load_explicit(&a->read, memory_order_acquire) >= BLOCKS) {
			a->overruns++;
			break;
		}
		struct block *block = &a->queue[w % BLOCKS];
		block->timestamp = start + (uint64_t)i * 1000000000 / RATE;
		block->frames = frames - i < FRAMES ? frames - i : FRAMES;
		memcpy(block->pcm, pcm + i, block->frames * sizeof(*pcm));
		atomic_store_explicit(&a->written, w + 1, memory_order_release);
	}
	return noErr;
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

void vs_audio_pump(struct vs_audio *a, obs_source_t *source, uint64_t epoch, uint64_t first_video)
{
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
}

struct vs_audio *vs_audio_start(void)
{
	AudioDeviceID device = vita_input();
	if (device == kAudioObjectUnknown)
		return NULL;

	/* The Vita sends S16LE. The macOS HAL presents interleaved float32. */
	AudioObjectPropertyAddress property = {
		kAudioDevicePropertyStreamFormat, kAudioObjectPropertyScopeInput,
		kAudioObjectPropertyElementMain
	};
	AudioStreamBasicDescription fmt = {0};
	UInt32 size = sizeof(fmt);
	if (AudioObjectGetPropertyData(device, &property, 0, NULL, &size, &fmt) != noErr ||
	    fmt.mFormatID != kAudioFormatLinearPCM || fmt.mSampleRate != RATE ||
	    fmt.mChannelsPerFrame != 2 || fmt.mBitsPerChannel != 32 ||
	    fmt.mBytesPerFrame != 2 * sizeof(float) || !(fmt.mFormatFlags & kAudioFormatFlagIsFloat) ||
	    (fmt.mFormatFlags & (kAudioFormatFlagIsNonInterleaved | kAudioFormatFlagIsBigEndian)))
		return NULL;

	struct vs_audio *a = bzalloc(sizeof(*a));
	a->device = device;
	atomic_init(&a->read, 0);
	atomic_init(&a->written, 0);
	OSStatus rc = AudioDeviceCreateIOProcID(device, input, a, &a->proc);
	if (rc == noErr) {
		rc = AudioDeviceStart(device, a->proc);
		if (rc == noErr)
			return a;
		AudioDeviceDestroyIOProcID(device, a->proc);
	}
	bfree(a);
	return NULL;
}

void vs_audio_stop(struct vs_audio *a)
{
	if (!a)
		return;
	AudioDeviceStop(a->device, a->proc);
	AudioDeviceDestroyIOProcID(a->device, a->proc);
	if (a->overruns)
		blog(LOG_WARNING, "[VitaStream] %u audio queue overruns", a->overruns);
	bfree(a);
}
