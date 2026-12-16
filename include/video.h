#ifndef VIDEO_H
#define VIDEO_H

#include <stddef.h>
#include <stdint.h>
#include <psp2kern/udcd.h>

#define MAX_UVC_VIDEO_FRAME_SIZE (1280u * 720u * 3u / 2u)

/* Light 960x544: full luma, then CbCr with half the rows of NV12 (480x136
 * pairs). 960x544 NV12 nearly fills USB 2.0, so each frame waits for the one
 * before it; this is 17% smaller. UVC has no name for the layout: it is
 * offered as the NV12 size with the same number of bytes, 800x544. */
#define VIDEO_LIGHT_WIDTH 800
#define VIDEO_LIGHT_HEIGHT 544
#define VIDEO_LIGHT_FRAME_SIZE (VIDEO_LIGHT_WIDTH * VIDEO_LIGHT_HEIGHT * 3u / 2u)
#define VIDEO_LIGHT_OUT_WIDTH 960
#define VIDEO_LIGHT_OUT_HEIGHT 544
/* Not sent: where the full-height conversion leaves its chroma. */
#define VIDEO_LIGHT_SCRATCH_SIZE (VIDEO_LIGHT_OUT_WIDTH * VIDEO_LIGHT_OUT_HEIGHT / 2u)
#define UVC_PAYLOAD_HEADER_SIZE 12
#define UVC_FRAME_PADDING_SIZE (16 - UVC_PAYLOAD_HEADER_SIZE)
#define UVC_PAYLOAD_SIZE(frame_size) (UVC_PAYLOAD_HEADER_SIZE + (frame_size))
#define MAX_UVC_PAYLOAD_TRANSFER_SIZE UVC_PAYLOAD_SIZE(MAX_UVC_VIDEO_FRAME_SIZE)

struct uvc_frame {
	unsigned char padding[UVC_FRAME_PADDING_SIZE];
	unsigned char header[UVC_PAYLOAD_HEADER_SIZE];
	unsigned char data[];
} __attribute__((packed));

_Static_assert(offsetof(struct uvc_frame, data) == 16,
	"IFTU destination must be 16-byte aligned");

struct uvc_video_buffer {
	struct uvc_frame *frame;
	uintptr_t data_paddr;
};

int uvc_video_init(SceUdcdEndpoint *endpoint);
void uvc_video_set_wake_event(SceUID event);
void uvc_video_finish_frame(void);
int uvc_video_prepare_unload(void);
int uvc_video_prepare(unsigned int frame_size, struct uvc_video_buffer *buffer);
int uvc_video_wait(void);
int uvc_video_submit(int fid);
#ifdef VITASTREAM_OBS_USB
#include "obs_usb.h"
void uvc_video_set_obs_endpoints(SceUdcdEndpoint *interrupt, SceUdcdEndpoint *bulk);
int uvc_video_submit_obs(const struct vs_stamp *stamp);
#endif
void uvc_video_cancel(void);
int uvc_video_release(void);
int uvc_video_term(void);

#endif
