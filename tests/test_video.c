#include <assert.h>
#include <limits.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "video.h"

#define MOCK_ERROR (-77)
#define FRAME_SIZE (960u * 544u * 3u / 2u)

static SceUdcdEndpoint endpoint = { .endpointNumber = 1 };
static struct {
	struct {
		void *base;
		unsigned int size;
		SceKernelMemBlockType type;
	} memory[8];
	SceUdcdDeviceRequest *queued;
	unsigned char *queued_copy;
	int event;
	unsigned int event_bits;
	int alloc_calls, base_calls, paddr_calls, live_blocks;
	int waits, sends, cancels, deletes;
	int fail_alloc, fail_base, fail_paddr;
	int fail_physical_page, contiguous_alloc_calls;
	unsigned int kernel_free, contiguous_free;
	int fail_event, fail_send, fail_free, fail_delete;
	int auto_complete, cancel_complete, complete_on_send;
	int completion_code;
	void (*on_wait)(void);
	void (*on_send)(void);
} mock;

static int contains(const void *base, unsigned int size, const void *address)
{
	return (uintptr_t)address >= (uintptr_t)base &&
		(uintptr_t)address < (uintptr_t)base + size;
}

static void complete(int status)
{
	SceUdcdDeviceRequest *req = mock.queued;
	assert(req);
	assert(memcmp(req->data, mock.queued_copy, req->size) == 0);
	mock.queued = NULL;
	free(mock.queued_copy);
	mock.queued_copy = NULL;
	req->returnCode = status;
	req->transmitted = 0;
	req->onComplete(req);
}

SceUID ksceKernelCreateEventFlag(const char *name, unsigned int attr,
	unsigned int bits, void *opt)
{
	(void)name;
	(void)attr;
	(void)opt;
	assert(!mock.event);
	if (mock.fail_event)
		return MOCK_ERROR;
	mock.event = 100;
	mock.event_bits = bits;
	return mock.event;
}

int ksceKernelDeleteEventFlag(SceUID id)
{
	assert(id == mock.event);
	assert(!mock.queued);
	if (mock.fail_delete)
		return MOCK_ERROR;
	mock.event = 0;
	mock.deletes++;
	return 0;
}

int ksceKernelSetEventFlag(SceUID id, unsigned int bits)
{
	assert(id == mock.event && mock.event);
	mock.event_bits |= bits;
	return 0;
}

int ksceKernelWaitEventFlagCB(SceUID id, unsigned int bits,
	unsigned int mode, unsigned int *out, SceUInt32 *timeout)
{
	assert(id == mock.event && mock.event);
	assert(mode == (SCE_EVENT_WAITOR | SCE_EVENT_WAITCLEAR_PAT));
	assert(timeout && *timeout > 0);
	mock.waits++;
	if (mock.on_wait) {
		void (*hook)(void) = mock.on_wait;
		mock.on_wait = NULL;
		hook();
	}
	if (!(mock.event_bits & bits) && mock.auto_complete && mock.queued)
		complete(mock.completion_code);
	if (!(mock.event_bits & bits))
		return SCE_KERNEL_ERROR_WAIT_TIMEOUT;
	if (out)
		*out = mock.event_bits;
	mock.event_bits &= ~bits;
	return 0;
}

SceUID ksceKernelAllocMemBlock(const char *name, SceKernelMemBlockType type,
	SceSize size, SceKernelAllocMemBlockKernelOpt *opt)
{
	(void)name;
	assert(type == 0x10208006 || type == SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW);
	assert(size && !(size & 4095));
	assert(opt && opt->size == sizeof(*opt));
	assert(opt->alignment == 4096);
	assert(opt->attr == (SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_PHYCONT |
		SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT));
	mock.alloc_calls++;
	if (type == SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW)
		mock.contiguous_alloc_calls++;
	if (mock.alloc_calls == mock.fail_physical_page)
		return SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE;
	if (mock.alloc_calls == mock.fail_alloc)
		return MOCK_ERROR;
	unsigned int *available = type == SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW ?
		&mock.contiguous_free : &mock.kernel_free;
	if (size > *available)
		return SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE;
	for (unsigned int i = 0; i < 8; i++) {
		if (!mock.memory[i].base) {
			mock.memory[i].base = malloc(size);
			assert(mock.memory[i].base);
			mock.memory[i].size = size;
			mock.memory[i].type = type;
			*available -= size;
			memset(mock.memory[i].base, 0xCC, size);
			mock.live_blocks++;
			return (SceUID)i + 1;
		}
	}
	abort();
}

int ksceKernelFreeMemBlock(SceUID id)
{
	assert(id >= 1 && id <= 8 && mock.memory[id - 1].base);
	assert(!mock.queued || !contains(mock.memory[id - 1].base,
		mock.memory[id - 1].size, mock.queued->data));
	if (mock.fail_free)
		return MOCK_ERROR;
	if (mock.memory[id - 1].type == SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW)
		mock.contiguous_free += mock.memory[id - 1].size;
	else
		mock.kernel_free += mock.memory[id - 1].size;
	free(mock.memory[id - 1].base);
	mock.memory[id - 1].base = NULL;
	mock.live_blocks--;
	return 0;
}

int ksceKernelGetMemBlockBase(SceUID id, void **base)
{
	assert(id >= 1 && id <= 8 && mock.memory[id - 1].base);
	if (++mock.base_calls == mock.fail_base)
		return MOCK_ERROR;
	*base = mock.memory[id - 1].base;
	return 0;
}

int ksceKernelGetPaddr(const void *addr, uintptr_t *paddr)
{
	if (++mock.paddr_calls == mock.fail_paddr)
		return MOCK_ERROR;
	*paddr = (uintptr_t)addr;
	return 0;
}

int ksceUdcdReqSend(SceUdcdDeviceRequest *req)
{
	assert(!mock.queued);
	assert(req->endpoint == &endpoint);
	assert(req->attributes == SCE_UDCD_DEVICE_REQUEST_ATTR_PHYCONT);
	assert(req->next == NULL && req->physicalAddress == NULL);
	assert(req->onComplete);
	assert(mock.event_bits == 0);
	if (mock.fail_send)
		return MOCK_ERROR;
	mock.queued = req;
	mock.queued_copy = malloc(req->size);
	assert(mock.queued_copy);
	memcpy(mock.queued_copy, req->data, req->size);
	mock.sends++;
	if (mock.on_send) {
		void (*hook)(void) = mock.on_send;
		mock.on_send = NULL;
		hook();
	}
	if (mock.complete_on_send)
		complete(mock.completion_code);
	return 0;
}

int ksceUdcdReqCancelAll(SceUdcdEndpoint *ep)
{
	assert(ep == &endpoint);
	mock.cancels++;
	if (mock.queued && mock.cancel_complete)
		complete(-3);
	return 0;
}

static void reset_mock(void)
{
	assert(!mock.event && !mock.live_blocks && !mock.queued);
	memset(&mock, 0, sizeof(mock));
	mock.auto_complete = mock.cancel_complete = 1;
	mock.kernel_free = mock.contiguous_free = 4u * 1024u * 1024u;
}

static void setup(void)
{
	reset_mock();
	assert(uvc_video_init(&endpoint) == 0);
	assert(uvc_video_init(&endpoint) < 0);
}

static void teardown(void)
{
	mock.fail_free = mock.fail_delete = 0;
	mock.cancel_complete = 1;
	assert(uvc_video_term() == 0);
	assert(uvc_video_term() == 0);
	assert(!mock.event && !mock.live_blocks && !mock.queued);
}

static void fill(struct uvc_video_buffer *buffer, unsigned int size, int value)
{
	assert(!mock.queued || !contains(buffer->frame,
		size + offsetof(struct uvc_frame, data), mock.queued->data));
	assert(buffer->data_paddr == (uintptr_t)buffer->frame->data);
	memset(buffer->frame->data, value, size);
}

static void test_overlap_and_backpressure(void)
{
	struct uvc_video_buffer first, second, third;
	setup();
	assert(uvc_video_prepare(FRAME_SIZE, &first) == 0);
	fill(&first, FRAME_SIZE, 1);
	assert(uvc_video_submit(0) == 0);
	assert(mock.waits == 0 && mock.queued);
	assert(uvc_video_prepare(FRAME_SIZE, &second) == 0);
#if UVC_FRAMEBUFFER_COUNT == 2
	assert(first.frame != second.frame);
	assert(mock.waits == 0 && mock.queued);
	assert(uvc_video_submit(1) == SCE_UDCD_ERROR_DRIVER_IN_PROGRESS);
#else
	assert(first.frame == second.frame);
	assert(mock.waits == 1 && !mock.queued);
#endif
	fill(&second, FRAME_SIZE, 2);
	assert(uvc_video_wait() == 0);
	assert(uvc_video_submit(1) == 0);
	assert(uvc_video_prepare(FRAME_SIZE, &third) == 0);
	assert(third.frame == first.frame);
	fill(&third, FRAME_SIZE, 3);
	assert(mock.alloc_calls == UVC_FRAMEBUFFER_COUNT);
	assert(mock.paddr_calls == UVC_FRAMEBUFFER_COUNT);
	assert(uvc_video_wait() == 0);
	assert(uvc_video_submit(0) == 0);
	teardown();
}

static void test_stalled_transfer_retains_resources(void)
{
	struct uvc_video_buffer buffer;
	setup();
	assert(uvc_video_prepare(FRAME_SIZE, &buffer) == 0);
	fill(&buffer, FRAME_SIZE, 4);
	assert(uvc_video_submit(0) == 0);
	mock.auto_complete = mock.cancel_complete = 0;
	assert(uvc_video_wait() == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	assert(uvc_video_prepare(FRAME_SIZE / 2, &buffer) ==
		SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	assert(uvc_video_release() == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	assert(uvc_video_term() == SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	assert(mock.live_blocks == UVC_FRAMEBUFFER_COUNT);
	assert(mock.event && mock.deletes == 0 && mock.queued);
	complete(-3);
	teardown();
}

static void test_resolution_changes_and_idle_release(void)
{
	struct uvc_video_buffer buffer;
	setup();
	assert(uvc_video_prepare(FRAME_SIZE, &buffer) == 0);
	fill(&buffer, FRAME_SIZE, 5);
	assert(uvc_video_submit(0) == 0);
	assert(uvc_video_prepare(480u * 272u * 3u / 2u, &buffer) == 0);
	assert(mock.waits == 1 && !mock.queued);
	assert(mock.alloc_calls == 2 * UVC_FRAMEBUFFER_COUNT);
	fill(&buffer, 480u * 272u * 3u / 2u, 6);
	assert(uvc_video_submit(1) == 0);
	uvc_video_cancel();
	assert(uvc_video_release() == 0);
	assert(!mock.live_blocks && !mock.queued);
	assert(mock.event_bits == 0);
	assert(uvc_video_prepare(FRAME_SIZE, &buffer) == 0);
	fill(&buffer, FRAME_SIZE, 7);
	assert(uvc_video_submit(0) == 0);
	teardown();
}

static void test_allocation_failures(void)
{
	for (int operation = 0; operation < 3; operation++) {
		for (int slot = 1; slot <= UVC_FRAMEBUFFER_COUNT; slot++) {
			struct uvc_video_buffer first, next;
			setup();
			if (operation == 0) mock.fail_alloc = slot;
			if (operation == 1) mock.fail_base = slot;
			if (operation == 2) mock.fail_paddr = slot;
			if (slot == 1) {
				assert(uvc_video_prepare(FRAME_SIZE, &first) == MOCK_ERROR);
				assert(mock.live_blocks == 0);
			} else {
				assert(uvc_video_prepare(FRAME_SIZE, &first) == 0);
				assert(mock.live_blocks == 1);
				fill(&first, FRAME_SIZE, 8);
				assert(uvc_video_submit(0) == 0);
				assert(uvc_video_prepare(FRAME_SIZE, &next) == 0);
				assert(mock.waits == 1 && next.frame == first.frame);
			}
			teardown();
		}
	}
}

static void test_submission_and_completion_errors(void)
{
	struct uvc_video_buffer first, retry;
	setup();
	assert(uvc_video_submit(0) < 0);
	assert(uvc_video_prepare(FRAME_SIZE, &first) == 0);
	fill(&first, FRAME_SIZE, 9);
	mock.fail_send = 1;
	assert(uvc_video_submit(0) == MOCK_ERROR);
	assert(!mock.queued && mock.event_bits == 0);
	assert(uvc_video_prepare(FRAME_SIZE, &retry) == 0);
	assert(retry.frame == first.frame);
	mock.fail_send = 0;
	assert(uvc_video_submit(0) == 0);
	mock.completion_code = MOCK_ERROR;
	assert(uvc_video_wait() == MOCK_ERROR);
	assert(!mock.queued);
	assert(uvc_video_wait() == 0);
	assert(uvc_video_release() == 0);
	teardown();
}

static void test_synchronous_completion_and_header(void)
{
	struct uvc_video_buffer buffer;
	setup();
	assert(uvc_video_prepare(FRAME_SIZE, &buffer) == 0);
	fill(&buffer, FRAME_SIZE, 10);
	assert(uvc_video_submit(1) == 0);
	assert(mock.queued->data == buffer.frame->header);
	assert(mock.queued->size == (int)(FRAME_SIZE + 12));
	assert(buffer.frame->header[0] == 12 && buffer.frame->header[1] == 0x83);
	for (int i = 2; i < 12; i++) assert(buffer.frame->header[i] == 0);
	complete(0);
	assert(uvc_video_wait() == 0);
	mock.complete_on_send = 1;
	for (int i = 0; i < 6; i++) {
		assert(uvc_video_prepare(FRAME_SIZE, &buffer) == 0);
		fill(&buffer, FRAME_SIZE, i);
		assert(uvc_video_wait() == 0);
		assert(uvc_video_submit(i & 1) == 0);
		assert(!mock.queued);
		assert(uvc_video_wait() == 0);
	}
	teardown();
}

static void test_size_and_alignment(void)
{
	static const unsigned int dimensions[][2] = {
		{960, 544}, {896, 504}, {864, 488}, {480, 272}, {1280, 720}, {800, 544}
	};
	struct uvc_video_buffer buffer;
	setup();
	assert(uvc_video_prepare(0, &buffer) < 0);
	assert(uvc_video_prepare(UINT_MAX, &buffer) < 0);
	assert(uvc_video_prepare(FRAME_SIZE, NULL) < 0);
	assert(offsetof(struct uvc_frame, data) == 16);
	for (unsigned int i = 0; i < sizeof(dimensions) / sizeof(dimensions[0]); i++) {
		unsigned int size = dimensions[i][0] * dimensions[i][1] * 3u / 2u;
		assert(uvc_video_prepare(size, &buffer) == 0);
		assert(((uintptr_t)buffer.frame->data & 15) == 0);
		unsigned int scratch = size == VIDEO_LIGHT_FRAME_SIZE ? VIDEO_LIGHT_SCRATCH_SIZE : 0;
		assert(mock.memory[0].size == ((size + scratch + 16u + 4095u) & ~4095u));
		fill(&buffer, size, 11);
		assert(uvc_video_submit(i & 1) == 0);
	}
	assert(uvc_video_prepare(4081, &buffer) == 0);
	assert(mock.memory[0].size == 8192);
	fill(&buffer, 4081, 12);
	assert(uvc_video_submit(0) == 0);
	teardown();
}

static void test_resource_cleanup_failures(void)
{
	struct uvc_video_buffer buffer;
	reset_mock();
	mock.fail_event = 1;
	assert(uvc_video_init(&endpoint) == MOCK_ERROR);
	assert(uvc_video_term() == 0);
	setup();
	assert(uvc_video_prepare(FRAME_SIZE, &buffer) == 0);
	mock.fail_free = 1;
	assert(uvc_video_release() == MOCK_ERROR);
	assert(mock.live_blocks == UVC_FRAMEBUFFER_COUNT);
	assert(uvc_video_prepare(FRAME_SIZE, &buffer) == MOCK_ERROR);
	mock.fail_free = 0;
	assert(uvc_video_release() == 0);
	mock.fail_delete = 1;
	assert(uvc_video_term() == MOCK_ERROR);
	assert(mock.event && mock.deletes == 0);
	teardown();
}

#define UVC_FRAME_UNCOMPRESSED(n) mock_frame_descriptor
#define FORMAT_INDEX_UNCOMPRESSED_NV12 1
#define VIDEO_FRAME_SIZE_NV12(w, h) ((w) * (h) * 3u / 2u)

struct mock_frame_descriptor {
	unsigned short wWidth, wHeight;
};
static struct {
	struct mock_frame_descriptor frames_uncompressed_nv12[6];
} video_streaming_descriptors = {
	{{960, 544}, {896, 504}, {864, 488}, {480, 272}, {1280, 720}, {800, 544}}
};
static atomic_uint uvc_capture_frame, uvc_pacing_epoch;
static atomic_int uvc_thread_run, stream, uvc_usb_yielded;

typedef struct {
	SceSize size;
	SceUID pid;
	unsigned int vblankcount;
	uintptr_t paddr;
	struct {
		void *base;
		unsigned int width, height, pitch, pixelformat;
	} framebuf;
} SceDisplayFrameBufInfo;

static struct {
	uintptr_t source, converted_source;
	unsigned int width, height, pitch;
	int queries, conversions, resolver_calls, scanline_reads, delays;
	int first_error, first_empty, all_error, all_empty, convert_error, resolver_error;
	int system_shown; /* the application's slot stands still */
	unsigned int vblank;
	int converted_slot, action, scanline_index, scanline_count;
	int scanlines[16];
	void (*on_delay)(void);
} capture;

#define KERNEL_PID 0x10005

static int capture_scanline(int head)
{
	assert(head == 2);
	capture.scanline_reads++;
	assert(capture.scanline_count > 0);
	int index = capture.scanline_index;
	if (capture.scanline_index + 1 < capture.scanline_count)
		capture.scanline_index++;
	return capture.scanlines[index];
}

int module_get_export_func(SceUID pid, const char *module, uint32_t library,
	uint32_t function, uintptr_t *address)
{
	assert(pid == KERNEL_PID);
	assert(!strcmp(module, "SceDisplay"));
	assert(library == 0x9FED47AC && function == 0x332C5410);
	capture.resolver_calls++;
	if (capture.resolver_error)
		return MOCK_ERROR;
	*address = (uintptr_t)capture_scanline;
	return 0;
}

int ksceKernelDelayThread(SceUInt32 microseconds)
{
	assert(microseconds == 250);
	capture.delays++;
	if (capture.on_delay) {
		void (*hook)(void) = capture.on_delay;
		capture.on_delay = NULL;
		hook();
	}
	return 0;
}

static int ksceDisplayGetPrimaryHead(void)
{
	return 2;
}

static int ksceDisplayGetProcFrameBufInternal(SceUID pid, int head, int index,
	SceDisplayFrameBufInfo *info)
{
	assert(pid == -1 && head == 2);
	assert(info->size == sizeof(*info));
	capture.queries++;
	if (capture.all_error || (!index && capture.first_error))
		return MOCK_ERROR;
	/* Both slots are read each time; only the visible one advances. */
	if (!index)
		capture.vblank++;
	info->vblankcount = !index && capture.system_shown ? 1 : capture.vblank;
	info->pid = index;
	info->framebuf.base = info;
	info->paddr = capture.all_empty || (!index && capture.first_empty) ? 0 : capture.source;
	info->framebuf.width = capture.width;
	info->framebuf.height = capture.height;
	info->framebuf.pitch = capture.pitch;
	return 0;
}

static int frame_convert_to_nv12(uintptr_t dst, const SceDisplayFrameBufInfo *info,
	int width, int height)
{
	struct uvc_video_buffer buffer = {
		.frame = (struct uvc_frame *)(dst - offsetof(struct uvc_frame, data)),
		.data_paddr = dst
	};
	assert(info->paddr == capture.source);
	capture.converted_source = info->paddr;
	capture.converted_slot = info->pid;
	capture.conversions++;
	if (capture.convert_error)
		return MOCK_ERROR;
	fill(&buffer, VIDEO_FRAME_SIZE_NV12(width, height), 0x44);
	return 0;
}

#include "capture.inc"

static void setup_capture(void)
{
	setup();
	memset(&capture, 0, sizeof(capture));
	capture.source = 0x1000;
	capture.width = 960;
	capture.height = 544;
	capture.pitch = 1024;
	uvc_capture_frame = 1;
	uvc_pacing_epoch = 1;
	uvc_thread_run = stream = 1;
}

static void change_capture_state(void)
{
	if (capture.action == 0)
		stream = 0;
	else if (capture.action == 1)
		uvc_thread_run = 0;
	else {
		if (capture.action == 2)
			uvc_capture_frame = 4;
		uvc_pacing_epoch++; /* includes a same-mode restart */
	}
}

static void advance_capture_source(void)
{
	capture.source += 0x1000;
}

static void test_capture_source_lookup(void)
{
	for (int fallback = 0; fallback < 3; fallback++) {
		setup_capture();
		capture.first_error = fallback == 1;
		capture.first_empty = fallback == 2;
		assert(send_frame(uvc_pacing_epoch) == 0);
		assert(capture.queries == 2 && capture.converted_slot == !!fallback);
		assert(capture.conversions == 1 && mock.sends == 1);
		teardown();
	}
	setup_capture();
	capture.all_error = 1;
	assert(send_frame(uvc_pacing_epoch) < 0);
	assert(capture.queries == 2 && capture.conversions == 0);
	teardown();
	setup_capture();
	capture.all_empty = 1;
	assert(send_frame(uvc_pacing_epoch) < 0);
	assert(capture.queries == 2 && capture.conversions == 0);
	teardown();
}

/* LiveArea over a running application: follow the slot that still advances. */
static void test_capture_follows_visible_slot(void)
{
	setup_capture();
	assert(send_frame(uvc_pacing_epoch) == 0 && capture.converted_slot == 0);
	capture.system_shown = 1;
	for (int i = 0; i < 20; i++)
		assert(send_frame(uvc_pacing_epoch) == 0);
	assert(capture.converted_slot == 1);
	capture.system_shown = 0;
	assert(send_frame(uvc_pacing_epoch) == 0 && capture.converted_slot == 0);
	teardown();
}

static void test_capture_prime(void)
{
	setup_capture();
	capture_prime();
	assert(mock.alloc_calls && !capture.queries && !capture.conversions && !mock.sends);
	assert(uvc_video_submit(0) == SCE_UDCD_ERROR_INVALID_ARGUMENT);
	assert(send_frame(uvc_pacing_epoch) == 0 && mock.queued);
	uvc_video_cancel();
	uvc_pacing_epoch++;
	capture_prime();
	assert(!mock.queued && mock.sends == 1 && capture.queries == 2);
	assert(send_frame(uvc_pacing_epoch) == 0 && mock.sends == 2);
	teardown();
}

static void test_capture_invalid_modes(void)
{
	setup_capture();
	uvc_capture_frame = 0;
	assert(send_frame(uvc_pacing_epoch) < 0);
	uvc_capture_frame = 7;
	assert(send_frame(uvc_pacing_epoch) < 0);
	assert(!mock.alloc_calls && !capture.queries && !mock.sends);
	teardown();
}

static void test_capture_state_changes_during_wait(void)
{
	for (int action = 0; action < 4; action++) {
		setup_capture();
		assert(send_frame(uvc_pacing_epoch) == 0);
		capture.action = action;
		mock.on_wait = change_capture_state;
		assert(send_frame(uvc_pacing_epoch) == 0);
		assert(mock.sends == 1 && !mock.queued);
		if (action == 2) {
			assert(send_frame(uvc_pacing_epoch) == 0);
			assert(mock.sends == 2);
			assert(mock.queued->size == (int)(480u * 272u * 3u / 2u + 12u));
		}
		teardown();
	}
}

static void test_capture_state_changes_during_submit(void)
{
	for (int action = 0; action < 4; action++) {
		setup_capture();
		capture.action = action;
		mock.on_send = change_capture_state;
		assert(send_frame(uvc_pacing_epoch) == 0);
		assert(mock.sends == 1 && mock.cancels == 1 && !mock.queued);
		teardown();
	}
}

static void test_capture_samples_source_after_buffer_wait(void)
{
	setup_capture();
	assert(send_frame(uvc_pacing_epoch) == 0);
	uvc_capture_frame = 4;
	mock.on_wait = advance_capture_source;
	assert(send_frame(uvc_pacing_epoch) == 0);
	assert(capture.queries == 4 && capture.conversions == 2);
	assert(capture.source == 0x2000 && mock.sends == 2);
	teardown();
}

static void test_capture_compat_surface_phase(void)
{
	setup_capture();
	capture.width = 480;
	capture.height = 272;
	capture.pitch = 512;
	capture.resolver_error = 1;
	assert(send_frame(uvc_pacing_epoch) == 0);
	assert(capture.resolver_calls == 1 && !capture.scanline_reads && !capture.delays);
	assert(capture.queries == 2 && capture.conversions == 1);
	teardown();

	setup_capture();
	capture.width = 480;
	capture.height = 272;
	capture.pitch = 512;
	int scanlines[] = {550, 560, 20, 160, 288};
	memcpy(capture.scanlines, scanlines, sizeof(scanlines));
	capture.scanline_count = sizeof(scanlines) / sizeof(scanlines[0]);
	capture.on_delay = advance_capture_source;
	assert(send_frame(uvc_pacing_epoch) == 0);
	assert(capture.resolver_calls == 1 && capture.scanline_reads == 5);
	assert(capture.delays == 4 && capture.queries == 4);
	assert(capture.converted_source == 0x2000 && capture.conversions == 1);
	assert(mock.sends == 1);
	teardown();

	setup_capture();
	capture.width = 480;
	capture.height = 272;
	capture.pitch = 512;
	int stopping_scanlines[] = {550, 560, 20, 288};
	memcpy(capture.scanlines, stopping_scanlines, sizeof(stopping_scanlines));
	capture.scanline_count = sizeof(stopping_scanlines) / sizeof(stopping_scanlines[0]);
	capture.on_delay = change_capture_state;
	assert(send_frame(uvc_pacing_epoch) == 0);
	assert(capture.delays == 1 && !capture.conversions && !mock.sends);
	teardown();

	setup_capture();
	capture.width = 480;
	capture.height = 272;
	capture.pitch = 512;
	capture.scanlines[0] = 550;
	capture.scanline_count = 1;
	assert(send_frame(uvc_pacing_epoch) == (int)0x80028005);
	assert(capture.scanline_reads == 80 && capture.delays == 79);
	assert(!capture.conversions && !mock.sends);
	teardown();
}

static void test_capture_conversion_and_transfer_errors(void)
{
	setup_capture();
	capture.convert_error = 1;
	assert(send_frame(uvc_pacing_epoch) == MOCK_ERROR);
	assert(mock.sends == 0);
	teardown();
	setup_capture();
	assert(send_frame(uvc_pacing_epoch) == 0);
	mock.completion_code = MOCK_ERROR;
	assert(send_frame(uvc_pacing_epoch) == MOCK_ERROR);
	assert(mock.sends == 1 && !mock.queued);
	mock.completion_code = 0;
	assert(send_frame(uvc_pacing_epoch) == 0);
	assert(mock.sends == 2);
	teardown();
}

#ifndef UVC_VIDEO_KERNEL_POOL
static void test_capture_preserves_kernel_memory(void)
{
	struct uvc_video_buffer first, next;
	const unsigned int frame_sizes[] = {FRAME_SIZE, MAX_UVC_VIDEO_FRAME_SIZE};
	for (unsigned int i = 0; i < sizeof(frame_sizes) / sizeof(frame_sizes[0]); i++) {
		setup();
		mock.kernel_free = 1024u * 1024u;
		assert(uvc_video_prepare(frame_sizes[i], &first) == 0);
		assert(mock.kernel_free == 1024u * 1024u);
		assert(mock.contiguous_alloc_calls == UVC_FRAMEBUFFER_COUNT);
		assert(mock.alloc_calls == UVC_FRAMEBUFFER_COUNT);
		assert(mock.live_blocks == UVC_FRAMEBUFFER_COUNT);
		for (int slot = 0; slot < UVC_FRAMEBUFFER_COUNT; slot++)
			assert(mock.memory[slot].type == SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW);
		fill(&first, frame_sizes[i], 0x45);
		assert(uvc_video_submit(0) == 0);
		assert(uvc_video_prepare(frame_sizes[i], &next) == 0);
		if (UVC_FRAMEBUFFER_COUNT == 2)
			assert(next.frame != first.frame && mock.queued);
		else
			assert(next.frame == first.frame && !mock.queued);
		teardown();
		assert(mock.kernel_free == 1024u * 1024u);
		assert(mock.contiguous_free == 4u * 1024u * 1024u);
	}
}

static void test_contiguous_pool_pressure(void)
{
	struct uvc_video_buffer first, next;
	const unsigned int block_size = (FRAME_SIZE + 16u + 4095u) & ~4095u;
	for (unsigned int capacity = 0; capacity <= 1; capacity++) {
		setup();
		mock.contiguous_free = capacity * block_size;
		int result = uvc_video_prepare(FRAME_SIZE, &first);
		assert(result == (capacity ? 0 : SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE));
		assert(mock.live_blocks == (int)capacity);
		assert(mock.kernel_free == 4u * 1024u * 1024u);
		assert(mock.alloc_calls == mock.contiguous_alloc_calls);
		if (capacity) {
			fill(&first, FRAME_SIZE, 0x46);
			assert(uvc_video_submit(0) == 0);
			assert(uvc_video_prepare(FRAME_SIZE, &next) == 0);
			assert(next.frame == first.frame && !mock.queued);
			assert(mock.waits == 1);
		} else {
			assert(uvc_video_submit(0) < 0);
		}
		teardown();
		assert(mock.contiguous_free == capacity * block_size);
	}

	setup();
	mock.contiguous_free = 0;
	assert(uvc_video_prepare(FRAME_SIZE, &first) == SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE);
	mock.contiguous_free = UVC_FRAMEBUFFER_COUNT * block_size;
	assert(uvc_video_prepare(FRAME_SIZE, &first) == 0);
	assert(mock.live_blocks == UVC_FRAMEBUFFER_COUNT);
	assert(mock.kernel_free == 4u * 1024u * 1024u);
	fill(&first, FRAME_SIZE, 0x47);
	assert(uvc_video_submit(0) == 0);
	teardown();
	assert(mock.contiguous_free == UVC_FRAMEBUFFER_COUNT * block_size);
}

static void test_contiguous_pool_errors_do_not_use_kernel_memory(void)
{
	struct uvc_video_buffer buffer;
	for (int slot = 1; slot <= UVC_FRAMEBUFFER_COUNT; slot++) {
		for (int operation = 0; operation < 2; operation++) {
			setup();
			if (operation == 0)
				mock.fail_physical_page = slot;
			else
				mock.fail_alloc = slot;
			int error = operation == 0 ? SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE : MOCK_ERROR;
			int result = uvc_video_prepare(FRAME_SIZE, &buffer);
			assert(result == (slot == 1 ? error : 0));
			assert(mock.alloc_calls == slot && mock.contiguous_alloc_calls == slot);
			assert(mock.live_blocks == slot - 1);
			assert(mock.kernel_free == 4u * 1024u * 1024u);
			teardown();
		}
	}
}
#else
static void test_kernel_pool_limits_and_no_fallback(void)
{
	struct uvc_video_buffer buffer;
	const unsigned int block_size = (MAX_UVC_VIDEO_FRAME_SIZE + 16u + 4095u) & ~4095u;
	setup();
	mock.contiguous_free = 26u * 1024u * 1024u;
	mock.kernel_free = block_size - 1;
	assert(uvc_video_prepare(MAX_UVC_VIDEO_FRAME_SIZE, &buffer) == SCE_KERNEL_ERROR_NO_FREE_PHYSICAL_PAGE);
	assert(mock.alloc_calls == 1 && !mock.live_blocks && !mock.contiguous_alloc_calls);
	assert(mock.contiguous_free == 26u * 1024u * 1024u);
	mock.kernel_free = block_size;
	assert(uvc_video_prepare(MAX_UVC_VIDEO_FRAME_SIZE, &buffer) == 0);
	assert(mock.live_blocks == 1 && mock.kernel_free == 0);
	assert(mock.memory[0].type == SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_NC_RW);
	assert(mock.memory[0].size == 1352u * 1024u);
	fill(&buffer, MAX_UVC_VIDEO_FRAME_SIZE, 0x49);
	assert(uvc_video_submit(0) == 0);
	assert(uvc_video_prepare(MAX_UVC_VIDEO_FRAME_SIZE, &buffer) == 0);
	assert(mock.live_blocks == 1 && !mock.queued);
	teardown();
	assert(mock.kernel_free == block_size && mock.contiguous_free == 26u * 1024u * 1024u);
}
#endif

static void test_application_requests_entire_contiguous_pool(void)
{
	struct uvc_video_buffer buffer;
	const unsigned int application_size = 26u * 1024u * 1024u;
	setup();
	mock.contiguous_free = application_size;
	assert(uvc_video_prepare(MAX_UVC_VIDEO_FRAME_SIZE, &buffer) == 0);
	/* A whole-pool application request fails if capture has any allocation
	 * in that pool. This models the 26 MiB request in the WiliWili dump. */
	int application_can_allocate = mock.contiguous_free >= application_size;
#ifdef UVC_VIDEO_KERNEL_POOL
	assert(application_can_allocate && !mock.contiguous_alloc_calls);
	mock.contiguous_free -= application_size;
	fill(&buffer, MAX_UVC_VIDEO_FRAME_SIZE, 0x48);
	assert(uvc_video_submit(0) == 0);
	assert(uvc_video_prepare(MAX_UVC_VIDEO_FRAME_SIZE, &buffer) == 0);
	assert(!mock.contiguous_free && mock.live_blocks == 1);
	mock.contiguous_free += application_size;
#else
	assert(!application_can_allocate && mock.contiguous_alloc_calls);
#endif
	teardown();
	assert(mock.contiguous_free == application_size);
}

int main(void)
{
	struct uvc_video_buffer buffer;
	assert(uvc_video_init(NULL) < 0);
	assert(uvc_video_prepare(FRAME_SIZE, &buffer) < 0);
	test_overlap_and_backpressure();
	test_stalled_transfer_retains_resources();
	test_resolution_changes_and_idle_release();
	test_allocation_failures();
#ifndef UVC_VIDEO_KERNEL_POOL
	test_capture_preserves_kernel_memory();
	test_contiguous_pool_pressure();
	test_contiguous_pool_errors_do_not_use_kernel_memory();
#else
	test_kernel_pool_limits_and_no_fallback();
#endif
	test_application_requests_entire_contiguous_pool();
	test_submission_and_completion_errors();
	test_synchronous_completion_and_header();
	test_size_and_alignment();
	test_resource_cleanup_failures();
	test_capture_source_lookup();
	test_capture_follows_visible_slot();
	test_capture_prime();
	test_capture_invalid_modes();
	test_capture_state_changes_during_wait();
	test_capture_state_changes_during_submit();
	test_capture_samples_source_after_buffer_wait();
	test_capture_compat_surface_phase();
	test_capture_conversion_and_transfer_errors();
#ifdef UVC_VIDEO_KERNEL_POOL
	printf("video: 18 test groups passed (single buffer, kernel-pool comparison)\n");
#else
	printf("video: 20 test groups passed (%d buffer configuration)\n", UVC_FRAMEBUFFER_COUNT);
#endif
	return 0;
}
