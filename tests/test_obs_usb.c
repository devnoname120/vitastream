#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "video.h"
#include "panel_timing.h"
#include "../obs/assemble.h"
#include "obs_winusb.h"

static SceUdcdEndpoint webcam, interrupt, bulk;
static SceUdcdDeviceRequest *queued[2];
static unsigned events, frames, fail_interrupt, resolution;
static void *backing;
static unsigned char expected[VS_IMAGE_BYTES];
static struct pair pairs[DEPTH];
static struct vs_stamp stamp = {VS_MAGIC, 12, 65535, 0xfffffff0};

SceUID ksceKernelCreateEventFlag(const char *name, unsigned attr, unsigned bits, void *opt)
{
	(void)name; (void)attr; (void)opt;
	events = bits;
	return 1;
}
int ksceKernelDeleteEventFlag(SceUID id) { assert(id == 1 && !events); return 0; }
int ksceKernelSetEventFlag(SceUID id, unsigned bits) { assert(id == 1); events |= bits; return 0; }
int ksceKernelWaitEventFlagCB(SceUID id, unsigned bits, unsigned mode, unsigned *out, SceUInt32 *timeout)
{
	assert(id == 1 && mode == SCE_EVENT_WAITCLEAR_PAT && !out && timeout);
	if ((events & bits) != bits)
		return SCE_KERNEL_ERROR_WAIT_TIMEOUT;
	events &= ~bits;
	return 0;
}
SceUID ksceKernelAllocMemBlock(const char *name, SceKernelMemBlockType type,
	SceSize size, SceKernelAllocMemBlockKernelOpt *opt)
{
	(void)name; (void)type; (void)opt;
	assert(!backing && size == ((vs_image_bytes(resolution) + 16u + 4095u) & ~4095u));
	backing = calloc(1, size);
	assert(backing);
	return 9;
}
int ksceKernelGetMemBlockBase(SceUID id, void **base) { assert(id == 9); *base = backing; return 0; }
int ksceKernelGetPaddr(const void *addr, uintptr_t *pa) { *pa = (uintptr_t)addr; return 0; }
int ksceKernelFreeMemBlock(SceUID id)
{
	assert(id == 9 && !queued[0] && !queued[1]);
	free(backing);
	backing = NULL;
	return 0;
}
int ksceUdcdReqSend(SceUdcdDeviceRequest *req)
{
	int lane = req->endpoint == &interrupt;
	assert(lane || req->endpoint == &bulk);
	unsigned prefix = vs_interrupt_bytes(resolution);
	unsigned total = vs_image_bytes(resolution) + 2 * sizeof(stamp);
	assert(req->size == (int)(lane ? prefix : total - prefix));
	assert(!queued[lane]);
	if (lane && fail_interrupt)
		return -42;
	queued[lane] = req;
	return 0;
}
int ksceUdcdReqCancelAll(SceUdcdEndpoint *ep)
{
	(void)ep;
	return SCE_UDCD_ERROR_DRIVER_IN_PROGRESS;
}
static void finish(int lane, int result)
{
	SceUdcdDeviceRequest *q = queued[lane];
	assert(q);
	queued[lane] = NULL;
	q->returnCode = result;
	q->onComplete(q);
}
static void received(void *ctx, const struct vs_stamp *tag, const uint8_t *pixels)
{
	(void)ctx;
	assert(!memcmp(&stamp, tag, sizeof(stamp)));
	assert(!memcmp(expected, pixels, vs_image_bytes(resolution)));
	frames++;
}
static void prepare(void)
{
	struct uvc_video_buffer b;
	unsigned bytes = vs_image_bytes(resolution);
	assert(uvc_video_prepare(bytes, &b) == 0);
	for (unsigned i = 0; i < bytes; i++)
		expected[i] = (i * 37 + (i >> 13) + stamp.sequence) & 255;
	memcpy(b.frame->data, expected, bytes);
}

static void test_panel_cadence(void)
{
	assert(vs_frame_duration(VS_TIMING_60, 2, true) == 33333333);
	assert(vs_frame_duration(0, 2, true) == 33366666);
	assert(vs_frame_duration(VS_TIMING_60, 4, true) == 66666666);
	assert(vs_wire_mode(VS_720) == (VS_NATIVE | VS_HALF));
	assert(vs_wire_mode(VS_720 | VS_OVERDRIVE) == (VS_NATIVE | VS_HALF | VS_OVERDRIVE));
	assert(!vs_wire_mode_valid(VS_720) && !vs_wire_mode_valid(0x400));
	assert(vs_video_period(65535) == 16683333);
	assert(vs_video_period(VS_TIMING_60) == 16666666);
	for (unsigned i = 0; i < sizeof(vs_panels) / sizeof(*vs_panels); i++) {
		const struct vs_panel *p = &vs_panels[i];
		uint32_t mode[14];
		memcpy(mode, p->mode, sizeof(mode));
		mode[2] = 0x81000000;
		assert(vs_panel_matches(p, mode));
		uint32_t width = mode[5], height = mode[6], area = width * height;
		mode[6]--;
		assert(!vs_panel_matches(p, mode)); /* never stack a second change */
		mode[6]++;
		assert(vs_line_counts(p, 0) == width * 3);
		assert(vs_line_counts(p, 1) == (width - 2) * 3);
		assert(mode[8] > VS_H_TRIM);
		assert(width - mode[8] - mode[9] - mode[10] == 960);
		assert(mode[6] - mode[11] - mode[12] - mode[13] == 544);

		/* Model the driver's integer scaling and one-line correction. */
		assert((uint64_t)area * (p->divisor + 1) <= UINT32_MAX);
		uint32_t extra = area * (p->divisor + 1) / p->divisor - area;
		assert(extra && extra < width);
		unsigned lines = 0, remainder = 0;
		for (unsigned frame = 0; frame < width; frame++) {
			remainder += extra;
			lines += height;
			if (remainder >= width) {
				remainder -= width;
				lines++;
			}
		}
		assert(!remainder && lines == area + extra);
		double hz = (60000.0 / 1001.0) * area / lines * width / (width - VS_H_TRIM);
		assert(hz > 59.9999 && hz < 60.0001);
	}
}

static const uint8_t *response;
static int reply(const void *data, unsigned length)
{
	response = data;
	return (int)length;
}

static void test_winusb(void)
{
	/* Windows reads the BOS header before requesting all capabilities. */
	assert(vs_winusb_request(0x80, 6, 0x0f00, 0, 5, reply) == 5);
	assert(response[0] == 5 && response[1] == 15 && response[2] == 33 && response[4] == 1);
	assert(vs_winusb_request(0x80, 6, 0x0f00, 0, 255, reply) == 33);
	assert(response[5] == 28 && response[6] == 16 && response[7] == 5);
	assert(response[29] == 178 && response[30] == 0 && response[32] == 0);
	unsigned code = response[31];
	assert(vs_winusb_request(0xc0, code, 0, 7, 10, reply) == 10);
	assert(vs_winusb_request(0xc0, code, 0, 7, 65535, reply) == 178);
	assert(response[8] == 178 && response[16] == 168 && response[24] == 160);
	assert(response[22] == 4 && response[22] == VS_INTERFACE);
	assert(!memcmp(response + 30, "WINUSB\0", 8));
	assert(response[46] == 132 && response[50] == 7 && response[52] == 42);
	assert(!memcmp(response + 54, u"DeviceInterfaceGUIDs", 42));
	assert(response[96] == 80 && response[98] == '{' && response[172] == '}');
	assert(!memcmp(response + 174, "\0\0\0", 4));
	assert(vs_winusb_request(0x80, 6, 0x0f01, 0, 5, reply) < 0);
	assert(vs_ms_legacy_query(0x80, 6, 0x03ee, 0));
	assert(!vs_ms_legacy_query(0x80, 6, 0x0301, 0));
	assert(vs_ms_legacy_query(0xc1, code, 4, 5));
	assert(!vs_ms_legacy_query(0xc1, code, 2, 5));
	assert(vs_winusb_request(0xc0, 6, 0x03ee, 0, 255, reply) == 18);
	assert(!memcmp(response + 2, u"MSFT100", 14) && response[16] == code);
	assert(vs_winusb_request(0xc0, code, 0, 4, 16, reply) == 16);
	assert(vs_winusb_request(0xc0, code, 0, 4, 255, reply) == 40);
	assert(response[8] == 1 && response[16] == 4 && !memcmp(response + 18, "WINUSB", 6));
	assert(vs_winusb_request(0xc0, code, 4, 5, 255, reply) == 146);
	assert(response[10] == 136 && response[14] == 7 && response[62] == 80);
	assert(!memcmp(response + 66, VS_INTERFACE_GUID, 80));
	assert(vs_winusb_request(0xc0, code, 2, 5, 255, reply) < 0);
	assert(vs_winusb_request(0xc1, code, 0, 7, 16, reply) < 0);
	assert(vs_winusb_request(0xc0, code, 1, 7, 16, reply) < 0);
	assert(vs_winusb_request(0xc0, code, 0, 7, 0, reply) < 0);
}

int main(void)
{
	test_winusb();
	test_panel_cadence();
	struct vs_receiver sink = {.frame = received};
	assert(uvc_video_init(&webcam) == 0);
	uvc_video_set_obs_endpoints(&interrupt, &bulk);
	for (resolution = VS_896; resolution < VS_720; resolution++) {
		sink.mode = resolution | VS_HALF;
		prepare();
		assert(uvc_video_submit_obs(&stamp) == 0);
		assert(join_part(pairs, &sink, queued[0]->data, SUFFIX, queued[0]->size));
		assert(join_part(pairs, &sink, queued[1]->data, PREFIX, queued[1]->size));
		finish(0, 0);
		finish(1, 0);
		assert(uvc_video_wait() == 0);
		stamp.sequence++;
	}
	assert(frames == VS_720 - 1);
	frames = 0;
	resolution = sink.mode = VS_NATIVE;
	for (int first = 0; first < 2; first++, stamp.sequence++, stamp.vblank++) {
		prepare();
		assert(uvc_video_submit_obs(&stamp) == 0);
		assert(join_part(pairs, &sink, queued[first]->data, first ? PREFIX : SUFFIX, queued[first]->size));
		assert(frames == (unsigned)first);
		finish(first, 0);
		assert(uvc_video_release() == SCE_KERNEL_ERROR_WAIT_TIMEOUT && backing);
		assert(join_part(pairs, &sink, queued[!first]->data, first ? SUFFIX : PREFIX, queued[!first]->size));
		finish(!first, 0);
		assert(uvc_video_wait() == 0 && frames == (unsigned)first + 1);
	}
	prepare();
	assert(uvc_video_submit_obs(&stamp) == 0);
	assert(join_part(pairs, &sink, queued[1]->data, PREFIX, VS_INTERRUPT_BYTES));
	assert(!join_part(pairs, &sink, queued[1]->data, PREFIX, VS_INTERRUPT_BYTES));
	/* A shorter suffix with the right stamp must not leave a hole. */
	uint8_t *tail = queued[0]->data;
	assert(!join_part(pairs, &sink, tail + 4, SUFFIX, VS_BULK_BYTES - 4));
	tail[VS_BULK_BYTES - 1] ^= 1;
	assert(!join_part(pairs, &sink, tail, SUFFIX, VS_BULK_BYTES) && frames == 2);
	/* Version 1 puts the suffix on interrupt at a different split. */
	tail[VS_BULK_BYTES - 1] ^= 1;
	struct pair *waiting = &pairs[stamp.sequence % DEPTH];
	waiting->parts = 0;
	uint8_t *base = queued[1]->data;
	const unsigned old_suffix = 130 * VS_PACKET;
	const unsigned old_prefix = VS_IMAGE_BYTES + 2 * sizeof(stamp) - old_suffix;
	assert(join_part(pairs, &sink, base + old_prefix, SUFFIX, old_suffix));
	assert(join_part(pairs, &sink, base, PREFIX, old_prefix));
	assert(frames == 3);
	finish(1, -5);
	finish(0, 0);
	assert(uvc_video_wait() == -5);
	prepare();
	fail_interrupt = 1;
	assert(uvc_video_submit_obs(&stamp) == -42);
	assert(uvc_video_release() == SCE_KERNEL_ERROR_WAIT_TIMEOUT && backing);
	finish(0, -3);
	assert(uvc_video_term() == 0 && !backing);
	puts("OBS USB: exact NV12, both completion orders, mismatched halves and DMA lifetime passed");
}
