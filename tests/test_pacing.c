#include <assert.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "uvc.h"

#define FORMAT_INDEX_UNCOMPRESSED_NV12 1
#define LOG(...) ((void)0)

typedef struct {
	uint16_t wValue;
	uint8_t bRequest;
} SceUdcdEP0DeviceRequest;

static struct uvc_streaming_control uvc_probe_control_setting;
static struct { unsigned char buffer[64]; } pending_recv;
static atomic_int stream, uvc_usb_yielded;
static atomic_int uvc_audio_wanted, uvc_audio_attach_pending;
atomic_uint uvc_capture_interval, uvc_capture_frame;
atomic_uint uvc_pacing_epoch;
static int uvc_event_flag_id = 42;
static unsigned int signals, events;

static int ksceKernelSetEventFlag(int id, unsigned int bits)
{
	assert(id == uvc_event_flag_id);
	events |= bits;
	signals++;
	return 0;
}

static unsigned int aborted;
static void uvc_video_cancel(void)
{
	assert(!stream);
	aborted++;
}

#include "controls.inc"
#include "pacing.inc"

static void negotiate(unsigned int selector, unsigned int interval)
{
	const struct uvc_streaming_control control = {
		.bFormatIndex = 1,
		.bFrameIndex = 1,
		.dwFrameInterval = interval
	};
	const SceUdcdEP0DeviceRequest request = {
		.wValue = selector << 8,
		.bRequest = UVC_SET_CUR
	};
	memcpy(pending_recv.buffer, &control, sizeof(control));
	uvc_handle_video_streaming_req_recv(&request);
}

static void start(unsigned int interval)
{
	stream = 0;
	assert(display_vblank_cb_func(0, 1, 0, NULL) == 0);
	negotiate(UVC_VS_COMMIT_CONTROL, interval);
	assert(stream);
	signals = 0;
}

static unsigned int notify(int count)
{
	unsigned int before = signals;
	events = 0;
	assert(display_vblank_cb_func(0, count, 0, NULL) == 0);
	assert(signals - before <= 1);
	assert(capture_due(events) == (signals != before));
	return signals - before;
}

static unsigned int run(unsigned int vblanks)
{
	unsigned int before = signals;
	for (unsigned int i = 0; i < vblanks; i++)
		notify(1);
	return signals - before;
}

static void test_rounded_supported_intervals(void)
{
	const struct { unsigned int interval, expected; } cases[] = {
		{166666, 600}, {166667, 600},
		{333333, 300}, {333334, 300},
		{500000, 200}
	};
	for (unsigned int i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		start(cases[i].interval);
		unsigned int count = run(600);
		printf("interval %u: %u captures / 600 vblanks (expected %u)\n",
			cases[i].interval, count, cases[i].expected);
		fflush(stdout);
		assert(count == cases[i].expected);
	}
}

static void test_fractional_phase(void)
{
	start(208333);
	assert(run(600) == 480);
	start(416666);
	assert(run(600) == 240);
	start(416667);
	unsigned int count = run(600);
	assert(count >= 239 && count <= 240);
	start(166833);
	assert(run(600) == 599);
}

static void test_coalesced_notifications(void)
{
	start(333333);
	assert(notify(5) == 1);
	assert(notify(1) == 1);
	assert(notify(1) == 0);
	assert(notify(1) == 1);
	start(166667);
	assert(notify(120) == 1);
	assert(notify(1) == 1);
}

static void test_invalid_counts_and_long_delays(void)
{
	start(333333);
	assert(notify(0) == 0);
	assert(notify(-1) == 0);
	assert(notify(INT_MIN) == 0);
	assert(notify(1) == 0);
	assert(notify(1) == 1);
	start(333333);
	assert(notify(INT_MAX) == 1);
	assert(notify(1) == 1);
	start(UINT_MAX);
	assert(run(600) == 0);
	assert(notify(INT_MAX) == 1);
	start(0);
	assert(run(600) == 600);
	start(1);
	assert(run(600) == 600);
}

static void test_stop_and_restart(void)
{
	start(333333);
	assert(notify(1) == 0);
	stream = 0;
	assert(notify(10) == 0);
	stream = 1;
	assert(notify(1) == 0);
	assert(notify(1) == 1);

	assert(notify(1) == 0);
	stream = 0;
	negotiate(UVC_VS_COMMIT_CONTROL, 333333);
	assert(notify(1) == 0);
	assert(notify(1) == 1);
}

static void test_committed_timing_only(void)
{
	start(333333);
	negotiate(UVC_VS_PROBE_CONTROL, 500000);
	assert(notify(1) == 0);
	assert(notify(1) == 1);
	assert(notify(1) == 0);
	negotiate(UVC_VS_COMMIT_CONTROL, 500000);
	assert(notify(1) == 0);
	assert(notify(1) == 0);
	assert(notify(1) == 1);
}

static void test_committed_frame_only(void)
{
	start(166666);
	unsigned int before = aborted;
	struct uvc_streaming_control control = {.bFormatIndex = 1,
		.bFrameIndex = 3, .dwFrameInterval = 166666};
	SceUdcdEP0DeviceRequest request = {.wValue = UVC_VS_PROBE_CONTROL << 8,
		.bRequest = UVC_SET_CUR};
	memcpy(pending_recv.buffer, &control, sizeof(control));
	uvc_handle_video_streaming_req_recv(&request);
	assert(uvc_capture_frame == 1 && aborted == before);
	request.wValue = UVC_VS_COMMIT_CONTROL << 8;
	uvc_handle_video_streaming_req_recv(&request);
	assert(uvc_capture_frame == 3 && aborted == before + 1);
	uvc_handle_video_streaming_req_recv(&request);
	assert(uvc_capture_frame == 3 && aborted == before + 2);
	control.bFormatIndex = 2;
	memcpy(pending_recv.buffer, &control, sizeof(control));
	uvc_handle_video_streaming_req_recv(&request);
	assert(!uvc_capture_frame);
}

static void test_control_wakeups(void)
{
	events = 0;
	start(166666);
	assert(events == 1 && !capture_due(events));
	assert(notify(1) == 1);
	assert(capture_due(events | 1)); /* simultaneous audio control */
	assert(!capture_due(1)); /* control alone */
	negotiate(UVC_VS_COMMIT_CONTROL, 333333);
	assert(!capture_due(events)); /* previous mode still had a pending frame */
	assert(notify(1) == 0);
	assert(notify(1) == 1);
}

static void test_audio_start_order(void)
{
	start(166666);
	uvc_audio_wanted = 1;
	assert(!audio_control_due(1, 0)); /* wake between vblanks */
	assert(audio_control_due(1, 1)); /* video already submitted */
	assert(audio_control_due(0, 0)); /* stalled */
	uvc_audio_attach_pending = 1;
	assert(audio_control_due(1, 0));
	uvc_audio_attach_pending = 0;
	uvc_audio_wanted = 0;
	assert(audio_control_due(1, 0));
	stream = 0;
	uvc_audio_wanted = 1;
	assert(audio_control_due(1, 0)); /* audio only */
}

int main(void)
{
	test_rounded_supported_intervals();
	test_fractional_phase();
	test_coalesced_notifications();
	test_invalid_counts_and_long_delays();
	test_stop_and_restart();
	test_committed_timing_only();
	test_control_wakeups();
	test_committed_frame_only();
	test_audio_start_order();
	puts("pacing: 9 test groups passed");
	return 0;
}
