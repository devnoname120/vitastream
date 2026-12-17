/* Reuse the USB ownership fixture; exercise production video.c with a camera lease. */
#define main original_video_fixture_main
#include "test_video.c"
#undef main
#include "video_camera.h"

enum { CAMERA_BYTES = 3686400 };
static struct {
	void *base;
	int available, held, revoked, acquisitions, returns, attempts, lowmemory;
	uint64_t now;
} camera;

uint64_t ksceKernelGetSystemTimeWide(void) { return camera.now; }
int vitastream_settings_lowmemory_on(void) { return camera.lowmemory; }
void video_camera_set_wake_event(SceUID event) { (void)event; }
int video_camera_prepare_unload(void) { return camera.acquisitions ? -1 : 0; }
int video_camera_revoked(void) { return camera.revoked; }
int video_camera_acquire(unsigned int bytes, struct uvc_video_buffer *buffer)
{
	assert(!camera.held && bytes <= CAMERA_BYTES);
	camera.attempts++;
	if (!camera.available) return -1;
	camera.revoked = 0;
	camera.held = 1; camera.acquisitions++;
	buffer->frame = camera.base;
	buffer->data_paddr = (uintptr_t)buffer->frame->data;
	return 0;
}
void video_camera_release(void)
{
	if (camera.held) { camera.held = 0; camera.returns++; }
}
static void begin(int available)
{
	memset(&camera, 0, sizeof(camera));
	camera.base = calloc(1, CAMERA_BYTES);
	assert(camera.base); camera.available = available;
	setup();
}
static void end(void)
{
	teardown(); assert(!camera.held); free(camera.base); camera.base = NULL;
}
static void request_camera(void)
{
	camera.revoked = 1;
	camera.available = 0;
	uvc_video_cancel();
}
static int borrowed(const struct uvc_video_buffer *b)
{
	uintptr_t base = (uintptr_t)camera.base, frame = (uintptr_t)b->frame;
	return frame >= base && frame < base + CAMERA_BYTES;
}
/* One borrowed frame in USB, the loan held, nothing allocated. */
static struct uvc_video_buffer queue_borrowed(void)
{
	struct uvc_video_buffer b;
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0);
	assert(camera.held && borrowed(&b) && !mock.alloc_calls);
	fill(&b, FRAME_SIZE, 1); assert(uvc_video_submit(0) == 0);
	uvc_video_finish_frame(); assert(camera.held);
	return b;
}
int main(void)
{
	struct uvc_video_buffer b, first;
	/* Low-memory mode never touches Camera, including on later frames or a
	 * resolution change, and always retains serial USB ownership. */
	begin(1); camera.lowmemory = 1;
	assert(uvc_video_prepare(FRAME_SIZE, &first) == 0);
	fill(&first, FRAME_SIZE, 20); assert(uvc_video_submit(0) == 0);
	for (int i = 0; i < 3; i++) {
		camera.now += 2000000;
		assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && b.frame == first.frame);
		assert(!mock.queued && !camera.held && !camera.attempts);
		fill(&b, FRAME_SIZE, 21); assert(uvc_video_submit(0) == 0);
	}
	assert(uvc_video_prepare(FRAME_SIZE / 2, &b) == 0);
	assert(!camera.attempts && mock.live_blocks == 1 && mock.alloc_calls == 2);
	end();

	/* Both frames live in the loan: conversion overlaps USB, and the loan
	 * outlives the first transfer because the next frame is in it too. */
	begin(1); first = queue_borrowed();
	for (int i = 0; i < 6; i++) {
		assert(uvc_video_prepare(FRAME_SIZE, &b) == 0);
		assert(mock.queued && borrowed(&b) && b.frame != first.frame);
		fill(&b, FRAME_SIZE, 2 + i);
		assert(uvc_video_wait() == 0 && camera.held);
		assert(uvc_video_submit(i & 1) == 0);
		uvc_video_finish_frame(); assert(camera.held);
		first = b;
	}
	assert(camera.acquisitions == 1 && !mock.alloc_calls);
	assert(uvc_video_release() == 0 && !camera.held); end();

	/* A frame that is never submitted returns an otherwise idle loan. */
	begin(1); assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && camera.held);
	uvc_video_finish_frame(); assert(!camera.held);
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && camera.held && borrowed(&b));
	assert(!mock.alloc_calls); end();

	/* ...but not one that still has a transfer in flight. */
	begin(1); queue_borrowed();
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0);
	uvc_video_finish_frame(); assert(camera.held && mock.queued); end();

	/* Unavailable camera backing keeps the only allocation in kernel memory. */
	begin(0); assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && !borrowed(&b));
	fill(&b, FRAME_SIZE, 4); assert(uvc_video_submit(0) == 0);
	assert(uvc_video_prepare(FRAME_SIZE, &first) == 0 && first.frame == b.frame);
	assert(mock.alloc_calls == 1 && !mock.contiguous_alloc_calls); end();

	/* With no room left in the kernel partition the frame comes out of the
	 * shared pool, and goes back as soon as Camera's backing is available. */
	begin(0); mock.kernel_free = 4096;
	assert(uvc_video_prepare(FRAME_SIZE, &first) == 0 && !borrowed(&first));
	assert(mock.alloc_calls == 2 && mock.contiguous_alloc_calls == 1);
	fill(&first, FRAME_SIZE, 5); assert(uvc_video_submit(0) == 0);
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && b.frame == first.frame);
	fill(&b, FRAME_SIZE, 6); assert(uvc_video_submit(1) == 0);
	camera.available = 1; camera.now = 1000000;
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && borrowed(&b));
	assert(camera.held && !mock.live_blocks);
	fill(&b, FRAME_SIZE, 7); assert(uvc_video_submit(0) == 0); end();

	/* No room anywhere is still an error, with nothing left behind. */
	begin(0); mock.kernel_free = mock.contiguous_free = 4096;
	assert(uvc_video_prepare(FRAME_SIZE, &b) < 0);
	assert(!mock.live_blocks && !camera.held); end();

	/* It is retried once per second; success drains and frees the owned buffer. */
	begin(0); assert(uvc_video_prepare(FRAME_SIZE, &first) == 0);
	fill(&first, FRAME_SIZE, 9); assert(uvc_video_submit(0) == 0);
	int attempts = camera.attempts;
	camera.available = 1; camera.now = 999999;
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && b.frame == first.frame);
	assert(camera.attempts == attempts);
	fill(&b, FRAME_SIZE, 10); assert(uvc_video_submit(1) == 0);
	camera.now = 1000000;
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && borrowed(&b));
	assert(camera.held && !mock.queued && !mock.live_blocks);
	fill(&b, FRAME_SIZE, 11); assert(uvc_video_submit(0) == 0); end();

	/* A stalled owned transfer keeps its buffer and returns the new loan. */
	begin(0); assert(uvc_video_prepare(FRAME_SIZE, &first) == 0);
	fill(&first, FRAME_SIZE, 9); mock.auto_complete = mock.cancel_complete = 0;
	assert(uvc_video_submit(0) == 0);
	camera.available = 1; camera.now = 1000000;
	assert(uvc_video_prepare(FRAME_SIZE, &b) == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	assert(!camera.held && mock.live_blocks == 1 && mock.queued);
	complete(0); end();

	/* Handoff while USB owns camera memory drains it before serial fallback,
	 * and capture returns to the loan after each close of the camera. */
	begin(1); queue_borrowed();
	for (int i = 0; i < 3; i++) {
		request_camera(); assert(camera.held);
		uvc_video_finish_frame();
		assert(uvc_video_prepare(FRAME_SIZE, &first) == 0 && !camera.held);
		assert(!borrowed(&first) && mock.live_blocks == 1);
		fill(&first, FRAME_SIZE, 12); assert(uvc_video_submit(0) == 0);
		camera.now += 1000000;
		assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && b.frame == first.frame);
		fill(&b, FRAME_SIZE, 13); assert(uvc_video_submit(1) == 0);
		camera.available = 1; camera.now += 1000000;
		assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && borrowed(&b));
		assert(camera.held && !mock.live_blocks);
		fill(&b, FRAME_SIZE, 14); assert(uvc_video_submit(0) == 0);
		uvc_video_finish_frame(); assert(camera.held);
	}
	end();

	/* The host stops reading and USB will not cancel: Camera gets its mutex
	 * back after a second, and nothing is borrowed, allocated or queued again
	 * until the transfer left behind completes. */
	begin(1); queue_borrowed(); mock.auto_complete = mock.cancel_complete = 0;
	int waits = mock.waits;
	assert(uvc_video_wait() == SCE_KERNEL_ERROR_WAIT_TIMEOUT && !camera.held);
	assert(mock.waits - waits == 20);
	int acquisitions = camera.acquisitions;
	for (int i = 0; i < 3; i++) {
		camera.now += 2000000;
		assert(uvc_video_prepare(FRAME_SIZE, &b) == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
		uvc_video_finish_frame();
	}
	assert(uvc_video_release() == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	assert(mock.queued && camera.acquisitions == acquisitions && !mock.alloc_calls);
	complete(0); camera.now += 2000000;
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && camera.held && borrowed(&b));
	end();

	/* Camera asks during the stall: it does not wait out the second. */
	begin(1); queue_borrowed(); mock.auto_complete = mock.cancel_complete = 0;
	request_camera(); waits = mock.waits;
	assert(uvc_video_prepare(FRAME_SIZE, &b) == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	assert(!camera.held && !mock.live_blocks && mock.waits - waits == 1);
	complete(-3); assert(uvc_video_prepare(FRAME_SIZE, &b) == 0 && !camera.held);
	assert(!borrowed(&b) && mock.live_blocks == 1); end();

	/* Revoke after conversion but before enqueue must not submit camera RAM. */
	begin(1); queue_borrowed();
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0); request_camera();
	(void)uvc_video_wait(); assert(camera.held);
	assert(uvc_video_submit(1) == SCE_UDCD_ERROR_DRIVER_IN_PROGRESS && !camera.held);
	end();

	/* Revoke racing enqueue requires a cancellation after enqueue as well. */
	begin(1); queue_borrowed();
	assert(uvc_video_prepare(FRAME_SIZE, &b) == 0); assert(uvc_video_wait() == 0);
	mock.on_send = request_camera; assert(uvc_video_submit(1) == 0);
	assert(mock.cancels >= 2 && camera.held);
	assert(uvc_video_wait() == -3 && !camera.held); end();

	/* Failed USB enqueue and resolution changes cannot leak a native mutex. */
	begin(1); queue_borrowed();
	assert(uvc_video_prepare(FRAME_SIZE / 2, &b) == 0 && camera.held && borrowed(&b));
	assert(!mock.queued);
	fill(&b, FRAME_SIZE / 2, 8); mock.fail_send = 1;
	assert(uvc_video_submit(1) == MOCK_ERROR); uvc_video_finish_frame();
	assert(!camera.held && !mock.alloc_calls && uvc_video_prepare_unload() < 0); end();
	puts("video camera: loan-only frames, repeated handoff, host stalls, automatic recovery and cancellation passed");
	return 0;
}
