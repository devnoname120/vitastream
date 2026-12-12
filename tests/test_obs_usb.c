#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "video.h"
#include "../obs/assemble.h"

static SceUdcdEndpoint webcam, interrupt, bulk;
static SceUdcdDeviceRequest *queued[2];
static unsigned events, frames, fail_interrupt;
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
	assert(!backing && size == 786432);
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
	assert(req->size == (int)(lane ? VS_INTERRUPT_BYTES : VS_BULK_BYTES));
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
	assert(!memcmp(expected, pixels, sizeof(expected)));
	frames++;
}
static void prepare(void)
{
	struct uvc_video_buffer b;
	assert(uvc_video_prepare(VS_IMAGE_BYTES, &b) == 0);
	for (unsigned i = 0; i < VS_IMAGE_BYTES; i++)
		expected[i] = (i * 37 + (i >> 13) + stamp.sequence) & 255;
	memcpy(b.frame->data, expected, VS_IMAGE_BYTES);
}

int main(void)
{
	struct vs_receiver sink = {.frame = received};
	assert(uvc_video_init(&webcam) == 0);
	uvc_video_set_obs_endpoints(&interrupt, &bulk);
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
