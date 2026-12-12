#ifndef VITASTREAM_OBS_USB_H
#define VITASTREAM_OBS_USB_H

#include <stdint.h>

/* High-speed interface 4, alternate 1. All integers are little endian.
 * The interrupt prefix and bulk suffix identify the same sampled image.
 * Everything between them is the original contiguous IFTU NV12 output. */
#define VS_INTERFACE 4
#define VS_SUBCLASS 0x56
#define VS_PROTOCOL 2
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

#endif
