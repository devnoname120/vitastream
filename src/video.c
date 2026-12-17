#include <psp2kern/kernel/sysmem.h>
#include <psp2kern/kernel/threadmgr.h>
#include <psp2/kernel/error.h>
#include <string.h>
#include "uvc.h"
#include "obs_usb.h"
#include "video.h"
#include "video_camera.h"
#include "settings.h"
#include "diagnostic.h"

#ifndef UVC_FRAMEBUFFER_COUNT
#define UVC_FRAMEBUFFER_COUNT 2
#endif
#if UVC_FRAMEBUFFER_COUNT != 1 && UVC_FRAMEBUFFER_COUNT != 2
#error UVC_FRAMEBUFFER_COUNT must be 1 or 2
#endif
#if defined(UVC_VIDEO_KERNEL_POOL) && !defined(UVC_VIDEO_CAMERA_BORROW) && UVC_FRAMEBUFFER_COUNT != 1
#error The kernel-pool comparison build must use one video buffer
#endif

static struct {
	SceUID uid;
	int borrowed;
	struct uvc_video_buffer buffer;
} slots[UVC_FRAMEBUFFER_COUNT] = {
	{ .uid = -1 },
#if UVC_FRAMEBUFFER_COUNT == 2
	{ .uid = -1 },
#endif
};

static SceUdcdEndpoint *video_endpoint;
static SceUID completion_event = -1;
static SceUdcdDeviceRequest request;
#ifdef VITASTREAM_OBS_USB
static SceUdcdEndpoint *obs_interrupt, *obs_bulk;
static SceUdcdDeviceRequest interrupt_request;
static unsigned int completion_mask = 1;

void uvc_video_set_obs_endpoints(SceUdcdEndpoint *interrupt, SceUdcdEndpoint *bulk)
{
	obs_interrupt = interrupt;
	obs_bulk = bulk;
}

static void interrupt_complete(SceUdcdDeviceRequest *req)
{
	(void)req;
	ksceKernelSetEventFlag(completion_event, 2);
}
#endif
static unsigned int allocated_size;
static unsigned int buffer_count;
static unsigned int next_buffer;
static int pending;
static int prepared;
static unsigned int pending_slot;
/* The last wait ran out: the host stopped reading with a transfer queued. */
static int stalled;
#ifdef UVC_VIDEO_CAMERA_BORROW
static uint64_t camera_retry_at;
static int camera_leased;

static void camera_lease_end(void)
{
	if (camera_leased) {
		video_camera_release();
		camera_leased = 0;
	}
}
#endif

void uvc_video_set_wake_event(SceUID event)
{
	video_camera_set_wake_event(event);
}

int uvc_video_prepare_unload(void)
{
	return video_camera_prepare_unload();
}

void uvc_video_finish_frame(void)
{
#ifdef UVC_VIDEO_CAMERA_BORROW
	/* Also runs after conversion errors and all pre-submit early returns. */
	if (!(pending && slots[pending_slot].borrowed))
		camera_lease_end();
#endif
	prepared = 0;
}

static void transfer_complete(SceUdcdDeviceRequest *req)
{
	(void)req;
	ksceKernelSetEventFlag(completion_event, 1);
}

int uvc_video_init(SceUdcdEndpoint *endpoint)
{
	if (!endpoint || completion_event >= 0)
		return SCE_UDCD_ERROR_INVALID_ARGUMENT;

	completion_event = ksceKernelCreateEventFlag("uvc_frame_req_evflag", 0, 0, NULL);
	if (completion_event < 0)
		return completion_event;

	video_endpoint = endpoint;
#ifdef UVC_VIDEO_CAMERA_BORROW
	camera_retry_at = 0;
#endif
	return 0;
}

static int wait_completion(SceUInt32 timeout)
{
#ifdef VITASTREAM_OBS_USB
	/* Wait for both DMA readers before returning either buffer to IFTU.
	 * A failed second enqueue leaves just the first reader to drain. */
	return ksceKernelWaitEventFlagCB(completion_event, completion_mask,
		SCE_EVENT_WAITCLEAR_PAT, NULL, &timeout);
#else
	return ksceKernelWaitEventFlagCB(completion_event, 1,
		SCE_EVENT_WAITOR | SCE_EVENT_WAITCLEAR_PAT, NULL, &timeout);
#endif
}

int uvc_video_wait(void)
{
	int ret = -1;

	if (!pending)
		return 0;

#ifdef UVC_VIDEO_CAMERA_BORROW
	/* Windows can stop reading without telling us, and SceUdcd then refuses
	 * to cancel the queued transfer. Keeping Camera's mutex for it would
	 * fail every later application launch, so the loan ends here as soon as
	 * Camera asks or the wait runs out. USB only reads this memory: the
	 * transfer left behind can at worst show the host one stale frame. */
	if (camera_leased) {
		for (unsigned int i = 0; i < 20 && ret < 0; i++) {
			int revoked = video_camera_revoked();

			ret = wait_completion(50000);
			if (ret < 0 && revoked)
				break;
		}
		if (ret < 0)
			camera_lease_end();
	} else
#endif
		ret = wait_completion(1000000);
	/* A timeout does not return ownership of the request or its DMA buffer. */
	if (ret < 0) {
		stalled = 1;
		return ret;
	}

	pending = stalled = 0;
#ifdef UVC_VIDEO_CAMERA_BORROW
	/* The frame converted during this transfer may live in the same loan. */
	if (slots[pending_slot].borrowed &&
	    !(prepared && slots[next_buffer].borrowed))
		camera_lease_end();
#endif
#ifdef VITASTREAM_OBS_USB
	if (completion_mask == 3 && interrupt_request.returnCode < 0)
		return interrupt_request.returnCode;
#endif
	return request.returnCode;
}

static int free_slot(unsigned int slot)
{
	int ret;

	if (slots[slot].borrowed) {
		/* The UID belongs to SceCamera; never pass it to FreeMemBlock. */
		slots[slot].borrowed = 0;
		memset(&slots[slot].buffer, 0, sizeof(slots[slot].buffer));
		return 0;
	}
	if (slots[slot].uid < 0)
		return 0;

	ret = ksceKernelFreeMemBlock(slots[slot].uid);
	if (ret < 0)
		return ret;

	slots[slot].uid = -1;
	memset(&slots[slot].buffer, 0, sizeof(slots[slot].buffer));
	return 0;
}

int uvc_video_release(void)
{
	int ret = uvc_video_wait();
	int error = 0;

	if (pending)
		return ret;
	uvc_video_finish_frame();

	allocated_size = buffer_count = next_buffer = 0;
	prepared = 0;
	for (unsigned int i = 0; i < UVC_FRAMEBUFFER_COUNT; i++) {
		ret = free_slot(i);
		if (ret < 0 && !error)
			error = ret;
	}
	return error;
}

static unsigned int slot_size(unsigned int frame_size)
{
	if (frame_size == VIDEO_LIGHT_FRAME_SIZE)
		frame_size += VIDEO_LIGHT_SCRATCH_SIZE;
	return (offsetof(struct uvc_frame, data) + frame_size + 4095u) & ~4095u;
}

static int allocate_slot(unsigned int slot, unsigned int frame_size)
{
	SceKernelAllocMemBlockKernelOpt opt;
	unsigned int size = slot_size(frame_size);
	int ret;

	memset(&opt, 0, sizeof(opt));
	opt.size = sizeof(opt);
	opt.attr = SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_PHYCONT |
		SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT;
	opt.alignment = 4096;
#ifdef UVC_VIDEO_CAMERA_BORROW
	diagnostic_record("owned video allocation requested bytes", size);
#endif
	/* The optional issue #4 comparison uses one bounded kernel buffer so an
	 * application can request the entire shared PhyCont pool. The comparison
	 * builds never fall back to the other pool on failure. */
	slots[slot].uid = ksceKernelAllocMemBlock("uvc_frame_buffer",
#ifdef UVC_VIDEO_KERNEL_POOL
		SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_NC_RW, size, &opt);
#ifdef UVC_VIDEO_CAMERA_BORROW
	/* Every application that comes and goes leaves the kernel partition with
	 * less to give: after a few of them it has no piece this large until the
	 * next reboot, and the picture would never start. The shared PhyCont pool
	 * is the last resort, and only until Camera's backing can be borrowed. */
	if (slots[slot].uid < 0)
		slots[slot].uid = ksceKernelAllocMemBlock("uvc_frame_buffer",
			SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW, size, &opt);
#endif
#else
		SCE_KERNEL_MEMBLOCK_TYPE_KERNEL_ROOT_PHYCONT_NC_RW, size, &opt);
#endif
	if (slots[slot].uid < 0)
		return slots[slot].uid;

	ret = ksceKernelGetMemBlockBase(slots[slot].uid, (void **)&slots[slot].buffer.frame);
	if (ret >= 0)
		ret = ksceKernelGetPaddr(slots[slot].buffer.frame->data,
			&slots[slot].buffer.data_paddr);
	if (ret < 0)
		free_slot(slot);
	return ret;
}

#ifdef UVC_VIDEO_CAMERA_BORROW
/* Every frame lives in Camera's idle backing whenever it can be borrowed. An
 * owned buffer comes out of the kernel partition, which games leave nearly
 * empty: once it runs out no other process can start and the system falls. */
static int camera_lease_begin(unsigned int size, struct uvc_video_buffer *base)
{
	int ret;

	if (vitastream_settings_lowmemory_on() ||
	    ksceKernelGetSystemTimeWide() < camera_retry_at)
		return -1;
	ret = video_camera_acquire(size * UVC_FRAMEBUFFER_COUNT, base);
	if (ret < 0) {
		camera_retry_at = ksceKernelGetSystemTimeWide() + 1000000;
		return ret;
	}
	camera_leased = 1;
	return 0;
}

static void camera_use(unsigned int size, const struct uvc_video_buffer *base)
{
	for (unsigned int i = 0; i < UVC_FRAMEBUFFER_COUNT; i++) {
		slots[i].borrowed = 1;
		slots[i].buffer.frame = (void *)((unsigned char *)base->frame + i * size);
		slots[i].buffer.data_paddr = base->data_paddr + i * size;
	}
	buffer_count = UVC_FRAMEBUFFER_COUNT;
}

static int prepare_buffers(unsigned int frame_size)
{
	struct uvc_video_buffer base;
	unsigned int size = slot_size(frame_size);
	int ret;

	if (buffer_count && allocated_size == frame_size) {
		if (slots[0].borrowed) {
			if (camera_leased && !video_camera_revoked())
				return 0;
			/* Between loans nothing is queued: the previous transfer
			 * owned the loan until it completed. */
			if (!camera_leased && camera_lease_begin(size, &base) == 0) {
				camera_use(size, &base);
				return 0;
			}
			camera_retry_at = ksceKernelGetSystemTimeWide() + 1000000;
		} else {
			if (camera_lease_begin(size, &base) < 0)
				return 0;
			/* Camera is idle again: give the kernel its memory back. */
			ret = uvc_video_wait();
			if (pending) {
				camera_lease_end();
				return ret;
			}
			ret = free_slot(0);
			if (ret < 0) {
				camera_lease_end();
				return ret;
			}
			camera_use(size, &base);
			next_buffer = 0;
			diagnostic_record("video camera recovered buffers", (int)buffer_count);
			return 0;
		}
	}

	/* First frame, another resolution, or Camera took its memory back. */
	ret = uvc_video_release();
	if (ret < 0)
		return ret;
	if (camera_lease_begin(size, &base) == 0) {
		camera_use(size, &base);
	} else {
		ret = allocate_slot(0, frame_size);
		if (ret < 0)
			return ret;
		buffer_count = 1;
	}
	allocated_size = frame_size;
	diagnostic_record("video buffers", (int)buffer_count);
	return 0;
}
#else
static int prepare_buffers(unsigned int frame_size)
{
	int ret;

	if (buffer_count && allocated_size == frame_size)
		return 0;
	ret = uvc_video_release();
	if (ret < 0)
		return ret;

	for (unsigned int i = 0; i < UVC_FRAMEBUFFER_COUNT; i++) {
		ret = allocate_slot(i, frame_size);
		if (ret < 0) {
			if (i == 0 || slots[i].uid >= 0) {
				buffer_count = 0;
				return ret;
			}
			/* Preserve serial capture when a second allocation is unavailable. */
			break;
		}
		buffer_count++;
	}
	allocated_size = frame_size;
	diagnostic_record("video allocated buffers", (int)buffer_count);
	return 0;
}
#endif

int uvc_video_prepare(unsigned int frame_size, struct uvc_video_buffer *buffer)
{
	int ret;

	if (completion_event < 0 || !buffer || !frame_size ||
		frame_size > MAX_UVC_VIDEO_FRAME_SIZE)
		return SCE_UDCD_ERROR_INVALID_ARGUMENT;

	/* Nobody is reading: borrow and convert nothing until they do. */
	if (stalled) {
		ret = uvc_video_wait();
		if (pending)
			return ret;
	}
	ret = prepare_buffers(frame_size);
	if (ret < 0)
		return ret;
	if (buffer_count == 1) {
		ret = uvc_video_wait();
		if (ret < 0)
			return ret;
	}

	*buffer = slots[next_buffer].buffer;
	prepared = 1;
	return 0;
}

static int submit_frame(int fid, const struct vs_stamp *stamp)
{
	struct uvc_frame *frame;
	int ret;

	if (pending)
		return SCE_UDCD_ERROR_DRIVER_IN_PROGRESS;
	if (!prepared || completion_event < 0)
		return SCE_UDCD_ERROR_INVALID_ARGUMENT;
#ifdef UVC_VIDEO_CAMERA_BORROW
	if (slots[next_buffer].borrowed && video_camera_revoked()) {
		uvc_video_finish_frame();
		return SCE_UDCD_ERROR_DRIVER_IN_PROGRESS;
	}
#endif

	frame = slots[next_buffer].buffer.frame;
	memset(frame->header, 0, sizeof(frame->header));
	frame->header[0] = UVC_PAYLOAD_HEADER_SIZE;
	frame->header[1] = UVC_STREAM_EOH | UVC_STREAM_EOF | (fid ? UVC_STREAM_FID : 0);
	request = (SceUdcdDeviceRequest){
		.endpoint = video_endpoint,
		.data = frame->header,
		.attributes = SCE_UDCD_DEVICE_REQUEST_ATTR_PHYCONT,
		.size = UVC_PAYLOAD_SIZE(allocated_size),
		.onComplete = transfer_complete
	};

#ifdef VITASTREAM_OBS_USB
	completion_mask = 1;
	if (stamp) {
		_Static_assert(offsetof(struct uvc_frame, data) == sizeof(*stamp),
			"OBS prefix must end at the IFTU output");
		unsigned size = VS_NATIVE;
		while (size < VS_720 && vs_image_bytes(size) != allocated_size)
			size++;
		unsigned total = allocated_size + 2 * sizeof(*stamp);
		unsigned capacity = (allocated_size + offsetof(struct uvc_frame, data) + 4095u) & ~4095u;
		if (size == VS_720 || total > capacity || !obs_bulk || !obs_interrupt)
			return SCE_UDCD_ERROR_INVALID_ARGUMENT;
		unsigned prefix = vs_interrupt_bytes(size);
		memcpy(frame, stamp, sizeof(*stamp));
		memcpy(frame->data + allocated_size, stamp, sizeof(*stamp));
		request.endpoint = obs_bulk;
		request.data = (unsigned char *)frame + prefix;
		request.size = total - prefix;
		interrupt_request = (SceUdcdDeviceRequest){
			.endpoint = obs_interrupt,
			.data = frame,
			.attributes = SCE_UDCD_DEVICE_REQUEST_ATTR_PHYCONT,
			.size = prefix,
			.onComplete = interrupt_complete
		};
	}
#else
	(void)stamp;
#endif
	pending = 1;
	pending_slot = next_buffer;
	ret = ksceUdcdReqSend(&request);
	if (ret < 0) {
		pending = 0;
		return ret;
	}
#ifdef VITASTREAM_OBS_USB
	if (stamp) {
		ret = ksceUdcdReqSend(&interrupt_request);
		if (ret < 0) {
			ksceUdcdReqCancelAll(obs_bulk);
			return ret;
		}
		completion_mask = 3;
	}
#endif
#ifdef UVC_VIDEO_CAMERA_BORROW
	if (slots[next_buffer].borrowed) {
		static int logged;
		if (!logged) {
			diagnostic_record("video camera buffer queued to USB", 1);
			logged = 1;
		}
		/* Close revoke versus enqueue: the pre-submit cancellation may have
		 * run before the request became visible to the USB driver. */
		if (video_camera_revoked())
			uvc_video_cancel();
	}
#endif

	prepared = 0;
	next_buffer = (next_buffer + 1) % buffer_count;
	return 0;
}

int uvc_video_submit(int fid)
{
	return submit_frame(fid, NULL);
}

#ifdef VITASTREAM_OBS_USB
int uvc_video_submit_obs(const struct vs_stamp *stamp)
{
	return submit_frame(0, stamp);
}
#endif

void uvc_video_cancel(void)
{
#ifdef VITASTREAM_OBS_USB
	if (obs_bulk)
		ksceUdcdReqCancelAll(obs_bulk);
	if (obs_interrupt)
		ksceUdcdReqCancelAll(obs_interrupt);
#endif
	if (video_endpoint)
		ksceUdcdReqCancelAll(video_endpoint);
}

int uvc_video_term(void)
{
	int ret;

	uvc_video_cancel();
	ret = uvc_video_release();
	if (ret < 0)
		return ret;

	if (completion_event >= 0) {
		ret = ksceKernelDeleteEventFlag(completion_event);
		if (ret < 0)
			return ret;
		completion_event = -1;
	}
	video_endpoint = NULL;
	return 0;
}
