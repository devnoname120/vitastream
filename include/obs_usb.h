#ifndef VITASTREAM_OBS_USB_H
#define VITASTREAM_OBS_USB_H

#include <stdint.h>

/* High-speed interface 4, alternate 1. All integers are little endian.
 * The interrupt prefix and bulk suffix identify the same sampled image.
 * Everything between them is the original contiguous IFTU NV12 output. */
#define VS_INTERFACE 4
#define VS_SUBCLASS 0x56
#define VS_PROTOCOL 3
#define VS_SET_MODE 0x55
/* Optional, live control on the active OBS alternate only. */
#define VS_SET_OUTPUTS 0x56
#define VS_SCREEN_OFF 1u
#define VS_AUDIO_OFF 2u
#define VS_OUTPUT_MASK (VS_SCREEN_OFF | VS_AUDIO_OFF)
#define VS_OUTPUT_SHIFT 17u
#define VS_DRAIN 0x53
#define VS_REQUEST_60 0x54
/* Only the low 16 bits carry the hardware vcount. */
#define VS_TIMING_60 (1u << 16)
#define VS_MAGIC 0x31545356u /* VST1 */
#define VS_WIDTH 960u
#define VS_HEIGHT 544u
#define VS_Y_BYTES (VS_WIDTH * VS_HEIGHT)
#define VS_IMAGE_BYTES (VS_Y_BYTES * 3u / 2u)
#define VS_PACKET 896u
#define VS_INTERRUPT_BYTES (132u * VS_PACKET)
#define VS_BULK_BYTES (VS_IMAGE_BYTES + 2u * sizeof(struct vs_stamp) - VS_INTERRUPT_BYTES)

struct vs_stamp {
	uint32_t magic;
	uint32_t sequence;
	uint32_t vblank;
	uint32_t sample_us;
};
_Static_assert(sizeof(struct vs_stamp) == 16, "unexpected VitaStream USB header");

/* Protocol 3 selects the mode before enabling the streaming alternate.
 * The first four sizes follow the webcam descriptor order, starting at 0.
 * 720p is an OBS output size and uses native input at half rate. */
enum vs_resolution {
	VS_NATIVE, VS_896, VS_864, VS_480, VS_720, VS_SIZE_COUNT
};
enum { VS_SIZE_MASK = 0xff, VS_HALF = 0x100, VS_OVERDRIVE = 0x200 };

struct vs_size {
	uint16_t width, height, packets;
};

static const struct vs_size vs_sizes[VS_SIZE_COUNT] = {
	{960, 544, 132}, {896, 504, 114}, {864, 488, 106}, {480, 272, 33},
	{1280, 720, 0}
};

static inline unsigned vs_image_bytes(unsigned size)
{
	return vs_sizes[size].width * vs_sizes[size].height * 3u / 2u;
}

static inline int vs_wire_mode_valid(unsigned mode)
{
	return !(mode & ~(VS_SIZE_MASK | VS_HALF | VS_OVERDRIVE)) &&
		(mode & VS_SIZE_MASK) < VS_720;
}

static inline unsigned vs_interrupt_bytes(unsigned size)
{
	return vs_sizes[size].packets * VS_PACKET;
}

#endif
