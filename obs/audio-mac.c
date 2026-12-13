#include "audio-internal.h"
#include <CoreAudio/CoreAudio.h>
#include <CoreAudio/HostTime.h>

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

struct vs_input {
	AudioDeviceID device;
	AudioDeviceIOProcID proc;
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
	vs_audio_push(a, b->mData, AUDIO_FORMAT_FLOAT, b->mDataByteSize / (2 * sizeof(float)), start);
	return noErr;
}

bool vs_input_poll(struct vs_audio *a)
{
	(void)a;
	return true;
}

struct vs_input *vs_input_open(struct vs_audio *a, struct libusb_device *usb)
{
	(void)usb;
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

	struct vs_input *in = bzalloc(sizeof(*in));
	in->device = device;
	if (AudioDeviceCreateIOProcID(device, input, a, &in->proc) == noErr) {
		if (AudioDeviceStart(device, in->proc) == noErr)
			return in;
		AudioDeviceDestroyIOProcID(device, in->proc);
	}
	bfree(in);
	return NULL;
}

void vs_input_close(struct vs_input *in)
{
	AudioDeviceStop(in->device, in->proc);
	AudioDeviceDestroyIOProcID(in->device, in->proc);
	bfree(in);
}
