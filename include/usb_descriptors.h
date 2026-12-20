#include "uvc.h"
#include "uac.h"
#include "video.h"

#ifdef VITASTREAM_OBS_USB
#include "obs_winusb.h"
/* SceUdcd assigns odd IN slots in driver order. The interrupt stream
 * needs the larger FIFO on slot 1. Audio stays on 3, UVC moves to 5.
 * The class-specific VS header is copied verbatim, unlike endpoint
 * descriptors whose logical numbers are remapped by SceUdcd. */
#define VIDEO_ENDPOINT_INDEX 3
#define VIDEO_ENDPOINT_ADDRESS 0x85
#define EXTRA_DESCRIPTOR_BYTES (2 * USB_DT_INTERFACE_SIZE + 2 * USB_DT_ENDPOINT_SIZE)
#define EXTRA_INTERFACES 1
#else
#define VIDEO_ENDPOINT_INDEX 1
#define VIDEO_ENDPOINT_ADDRESS 0x81
/* The serial port takes the endpoints that the OBS build needs. */
#define VITASTREAM_SERIAL
#define EXTRA_DESCRIPTOR_BYTES (2 * USB_DT_INTERFACE_SIZE + 3 * USB_DT_ENDPOINT_SIZE + \
	sizeof(serial_descriptors))
#define EXTRA_INTERFACES 2
#define VS_BCD_USB 0x0200
#define VS_BCD_DEVICE 0x0101 /* 1.01 added the serial port */
#endif

/*
 * USB definitions
 */

#define USB_DT_CS_DEVICE		(USB_CTRLTYPE_TYPE_CLASS | USB_DT_DEVICE)
#define USB_DT_CS_CONFIG		(USB_CTRLTYPE_TYPE_CLASS | USB_DT_CONFIG)
#define USB_DT_CS_STRING		(USB_CTRLTYPE_TYPE_CLASS | USB_DT_STRING)
#define USB_DT_CS_INTERFACE		(USB_CTRLTYPE_TYPE_CLASS | USB_DT_INTERFACE)
#define USB_DT_CS_ENDPOINT		(USB_CTRLTYPE_TYPE_CLASS | USB_DT_ENDPOINT)

/*
 * UVC Configurable options
 */

#define CONTROL_INTERFACE 		0
#define STREAM_INTERFACE		1
#define AUDIO_CONTROL_INTERFACE		2
#define AUDIO_STREAM_INTERFACE		3
#define SERIAL_CONTROL_INTERFACE	4
#define SERIAL_DATA_INTERFACE		5

#define INTERFACE_CTRL_ID		0
#define INPUT_TERMINAL_ID		1
#define OUTPUT_TERMINAL_ID		2

#define AUDIO_INPUT_TERMINAL_ID		1
#define AUDIO_OUTPUT_TERMINAL_ID	2

#define FORMAT_INDEX_UNCOMPRESSED_NV12	1

/*
 * Helper macros
 */

#define VIDEO_FRAME_SIZE_NV12(w, h)		(((w) * (h) * 3) / 2)

#define FRAME_BITRATE(w, h, bpp, interval)	(((w) * (h) * (bpp)) / ((interval) * 100 * 1E-9))
#define FPS_TO_INTERVAL(fps)			((1E9 / 100) / (fps))

/* Interface Association Descriptor */
static
unsigned char interface_association_descriptor[] = {
	UVC_INTERFACE_ASSOCIATION_DESC_SIZE,		/* Descriptor Size: 8 */
	UVC_INTERFACE_ASSOCIATION_DESCRIPTOR_TYPE,	/* Interface Association Descr Type: 11 */
	0x00,						/* I/f number of first VideoControl i/f */
	0x02,						/* Number of Video i/f */
	USB_CLASS_VIDEO,				/* CC_VIDEO : Video i/f class code */
	UVC_SC_VIDEO_INTERFACE_COLLECTION,		/* SC_VIDEO_INTERFACE_COLLECTION : Subclass code */
	UVC_PC_PROTOCOL_UNDEFINED,			/* Protocol : Not used */
	0x00,						/* String desc index for interface */
};

/*
 * SceUdcd ignores the configuration descriptor's extra field on firmware
 * 3.60. The existing descriptor hook inserts the UVC IAD after the
 * configuration descriptor. The UAC IAD is attached to the video endpoint so
 * that SceUdcd serializes it immediately before the AudioControl interface.
 */
static const unsigned char audio_interface_association_descriptor[] = {
	0x08,						/* bLength */
	UAC_INTERFACE_ASSOCIATION_DESCRIPTOR_TYPE,	/* bDescriptorType */
	AUDIO_CONTROL_INTERFACE,			/* bFirstInterface */
	0x02,						/* bInterfaceCount */
	USB_CLASS_AUDIO,				/* bFunctionClass */
	0x00,						/* bFunctionSubClass */
	0x00,						/* bFunctionProtocol */
	0x00,						/* iFunction */
};

static const unsigned char audio_control_descriptors[] = {
	/* Class-specific AudioControl header */
	0x09, UAC_CS_INTERFACE, UAC_AC_HEADER,
	0x00, 0x01,					/* bcdADC 1.00 */
	0x1E, 0x00,					/* wTotalLength */
	0x01, AUDIO_STREAM_INTERFACE,

	/* Stereo line input terminal: the Vita's final output mix */
	0x0C, UAC_CS_INTERFACE, UAC_AC_INPUT_TERMINAL,
	AUDIO_INPUT_TERMINAL_ID,
	(UAC_TERMINAL_LINE_CONNECTOR & 0xFF),
	(UAC_TERMINAL_LINE_CONNECTOR >> 8),
	0x00,						/* bAssocTerminal */
	UAC_CHANNEL_COUNT,
	0x03, 0x00,					/* left + right front */
	0x00,						/* iChannelNames */
	0x00,						/* iTerminal */

	/* USB streaming output terminal */
	0x09, UAC_CS_INTERFACE, UAC_AC_OUTPUT_TERMINAL,
	AUDIO_OUTPUT_TERMINAL_ID,
	(UAC_TERMINAL_USB_STREAMING & 0xFF),
	(UAC_TERMINAL_USB_STREAMING >> 8),
	0x00,						/* bAssocTerminal */
	AUDIO_INPUT_TERMINAL_ID,				/* bSourceID */
	0x00,						/* iTerminal */
};

static const unsigned char audio_streaming_descriptors[] = {
	/* AS general descriptor */
	0x07, UAC_CS_INTERFACE, UAC_AS_GENERAL,
	AUDIO_OUTPUT_TERMINAL_ID,				/* bTerminalLink */
	0x01,						/* bDelay */
	(UAC_FORMAT_PCM & 0xFF), (UAC_FORMAT_PCM >> 8),

	/* Type I, stereo, signed 16-bit PCM at one discrete rate */
	0x0B, UAC_CS_INTERFACE, UAC_AS_FORMAT_TYPE,
	UAC_FORMAT_TYPE_I,
	UAC_CHANNEL_COUNT,
	UAC_BYTES_PER_SAMPLE,
	0x10,						/* bBitResolution */
	0x01,						/* bSamFreqType */
	(UAC_SAMPLE_RATE & 0xFF),
	((UAC_SAMPLE_RATE >> 8) & 0xFF),
	((UAC_SAMPLE_RATE >> 16) & 0xFF),
};

/*
 * SceUdcd always serializes the standard seven-byte endpoint body and then
 * appends this block. The first two bytes complete the UAC1 nine-byte standard
 * endpoint descriptor; the remaining seven are its class-specific descriptor.
 */
static const unsigned char audio_endpoint_descriptors[] = {
	0x00,						/* bRefresh */
	0x00,						/* bSynchAddress */
	0x07, UAC_CS_ENDPOINT, UAC_ENDPOINT_GENERAL,
	0x00,						/* bmAttributes */
	0x00,						/* bLockDelayUnits */
	0x00, 0x00,					/* wLockDelay */

#ifdef VITASTREAM_SERIAL
	/* The serial port IAD, serialized before its first interface */
	0x08, UAC_INTERFACE_ASSOCIATION_DESCRIPTOR_TYPE,
	SERIAL_CONTROL_INTERFACE, 0x02,
	0x02, 0x02, 0x00,				/* CDC, ACM */
	0x00,						/* iFunction */
#endif
};

#ifdef VITASTREAM_SERIAL
/* CDC ACM functional descriptors: header, call management, ACM, union. */
static const unsigned char serial_descriptors[] = {
	0x05, 0x24, 0x00, 0x10, 0x01,
	0x05, 0x24, 0x01, 0x00, SERIAL_DATA_INTERFACE,
	0x04, 0x24, 0x02, 0x02,
	0x05, 0x24, 0x06, SERIAL_CONTROL_INTERFACE, SERIAL_DATA_INTERFACE,
};
#endif

_Static_assert(sizeof(interface_association_descriptor) == 8,
	"unexpected UVC IAD size");
_Static_assert(sizeof(audio_interface_association_descriptor) == 8,
	"unexpected UAC IAD size");
_Static_assert(sizeof(audio_control_descriptors) == 30,
	"unexpected UAC AudioControl descriptor size");
_Static_assert(sizeof(audio_streaming_descriptors) == 18,
	"unexpected UAC AudioStreaming descriptor size");
#ifdef VITASTREAM_SERIAL
#define SERIAL_IAD_BYTES 8
#else
#define SERIAL_IAD_BYTES 0
#endif
_Static_assert(sizeof(audio_endpoint_descriptors) == 9 + SERIAL_IAD_BYTES,
	"unexpected UAC endpoint extension size");

DECLARE_UVC_HEADER_DESCRIPTOR(1);

static struct __attribute__((packed)) {
	struct UVC_HEADER_DESCRIPTOR(1) header_descriptor;
	struct uvc_input_terminal_descriptor input_terminal_descriptor;
	struct uvc_output_terminal_descriptor output_terminal_descriptor;
} video_control_descriptors = {
	.header_descriptor = {
		.bLength			= sizeof(video_control_descriptors.header_descriptor),
		.bDescriptorType		= USB_DT_CS_INTERFACE,
		.bDescriptorSubType		= UVC_VC_HEADER,
		.bcdUVC				= 0x0110,
		.wTotalLength			= sizeof(video_control_descriptors),
		.dwClockFrequency		= 48000000,
		.bInCollection			= 1,
		.baInterfaceNr			= {STREAM_INTERFACE},
	},
	.input_terminal_descriptor = {
		.bLength			= sizeof(video_control_descriptors.input_terminal_descriptor),
		.bDescriptorType		= USB_DT_CS_INTERFACE,
		.bDescriptorSubType		= UVC_VC_INPUT_TERMINAL,
		.bTerminalID			= INPUT_TERMINAL_ID,
		.wTerminalType			= UVC_ITT_VENDOR_SPECIFIC,
		.bAssocTerminal			= 0,
		.iTerminal			= 0,
	},
	.output_terminal_descriptor = {
		.bLength			= sizeof(video_control_descriptors.output_terminal_descriptor),
		.bDescriptorType		= USB_DT_CS_INTERFACE,
		.bDescriptorSubType		= UVC_VC_OUTPUT_TERMINAL,
		.bTerminalID			= OUTPUT_TERMINAL_ID,
		.wTerminalType			= UVC_TT_STREAMING,
		.bAssocTerminal			= 0,
		.bSourceID			= INPUT_TERMINAL_ID,
		.iTerminal			= 0,
	},
};

DECLARE_UVC_INPUT_HEADER_DESCRIPTOR(1, 1);
DECLARE_UVC_FRAME_UNCOMPRESSED(2);

static struct __attribute__((packed)) {
	struct UVC_INPUT_HEADER_DESCRIPTOR(1, 1) input_header_descriptor;
	struct uvc_format_uncompressed format_uncompressed_nv12;
	struct UVC_FRAME_UNCOMPRESSED(2) frames_uncompressed_nv12[6];
	struct uvc_color_matching_descriptor format_uncompressed_nv12_color_matching;
} video_streaming_descriptors = {
	.input_header_descriptor = {
		.bLength			= sizeof(video_streaming_descriptors.input_header_descriptor),
		.bDescriptorType		= USB_DT_CS_INTERFACE,
		.bDescriptorSubType		= UVC_VS_INPUT_HEADER,
		.bNumFormats			= 1,
		.wTotalLength			= sizeof(video_streaming_descriptors),
		.bEndpointAddress		= VIDEO_ENDPOINT_ADDRESS,
		.bmInfo				= 0,
		.bTerminalLink			= OUTPUT_TERMINAL_ID,
		.bStillCaptureMethod		= 0,
		.bTriggerSupport		= 0,
		.bTriggerUsage			= 0,
		.bControlSize			= 1,
		.bmaControls			= {{0}, },
	},
	.format_uncompressed_nv12 = {
		.bLength			= sizeof(video_streaming_descriptors.format_uncompressed_nv12),
		.bDescriptorType		= USB_DT_CS_INTERFACE,
		.bDescriptorSubType		= UVC_VS_FORMAT_UNCOMPRESSED,
		.bFormatIndex			= FORMAT_INDEX_UNCOMPRESSED_NV12,
		.bNumFrameDescriptors		= 6,
		.guidFormat			= UVC_GUID_FORMAT_NV12,
		.bBitsPerPixel			= 12,
		.bDefaultFrameIndex		= 1,
		.bAspectRatioX			= 0,
		.bAspectRatioY			= 0,
		.bmInterfaceFlags		= 0,
		.bCopyProtect			= 0,
	},
	.frames_uncompressed_nv12 = {
		(struct UVC_FRAME_UNCOMPRESSED(2)){
			.bLength			= UVC_DT_FRAME_UNCOMPRESSED_SIZE(2),
			.bDescriptorType		= USB_DT_CS_INTERFACE,
			.bDescriptorSubType		= UVC_VS_FRAME_UNCOMPRESSED,
			.bFrameIndex			= 1,
			.bmCapabilities			= 0,
			.wWidth				= 960,
			.wHeight			= 544,
			.dwMinBitRate			= FRAME_BITRATE(960, 544, 12, FPS_TO_INTERVAL(30)),
			.dwMaxBitRate			= FRAME_BITRATE(960, 544, 12, FPS_TO_INTERVAL(60)),
			.dwMaxVideoFrameBufferSize	= VIDEO_FRAME_SIZE_NV12(960, 544),
			.dwDefaultFrameInterval		= FPS_TO_INTERVAL(60),
			.bFrameIntervalType		= 2,
			.dwFrameInterval		= {FPS_TO_INTERVAL(60), FPS_TO_INTERVAL(30)},
		},
		(struct UVC_FRAME_UNCOMPRESSED(2)){
			.bLength			= UVC_DT_FRAME_UNCOMPRESSED_SIZE(2),
			.bDescriptorType		= USB_DT_CS_INTERFACE,
			.bDescriptorSubType		= UVC_VS_FRAME_UNCOMPRESSED,
			.bFrameIndex			= 2,
			.bmCapabilities			= 0,
			.wWidth				= 896,
			.wHeight			= 504,
			.dwMinBitRate			= FRAME_BITRATE(896, 504, 12, FPS_TO_INTERVAL(30)),
			.dwMaxBitRate			= FRAME_BITRATE(896, 504, 12, FPS_TO_INTERVAL(60)),
			.dwMaxVideoFrameBufferSize	= VIDEO_FRAME_SIZE_NV12(896, 504),
			.dwDefaultFrameInterval		= FPS_TO_INTERVAL(60),
			.bFrameIntervalType		= 2,
			.dwFrameInterval		= {FPS_TO_INTERVAL(60), FPS_TO_INTERVAL(30)},
		},
		(struct UVC_FRAME_UNCOMPRESSED(2)){
			.bLength			= UVC_DT_FRAME_UNCOMPRESSED_SIZE(2),
			.bDescriptorType		= USB_DT_CS_INTERFACE,
			.bDescriptorSubType		= UVC_VS_FRAME_UNCOMPRESSED,
			.bFrameIndex			= 3,
			.bmCapabilities			= 0,
			.wWidth				= 864,
			.wHeight			= 488,
			.dwMinBitRate			= FRAME_BITRATE(864, 488, 12, FPS_TO_INTERVAL(30)),
			.dwMaxBitRate			= FRAME_BITRATE(864, 488, 12, FPS_TO_INTERVAL(60)),
			.dwMaxVideoFrameBufferSize	= VIDEO_FRAME_SIZE_NV12(864, 488),
			.dwDefaultFrameInterval		= FPS_TO_INTERVAL(60),
			.bFrameIntervalType		= 2,
			.dwFrameInterval		= {FPS_TO_INTERVAL(60), FPS_TO_INTERVAL(30)},
		},
		(struct UVC_FRAME_UNCOMPRESSED(2)){
			.bLength			= UVC_DT_FRAME_UNCOMPRESSED_SIZE(2),
			.bDescriptorType		= USB_DT_CS_INTERFACE,
			.bDescriptorSubType		= UVC_VS_FRAME_UNCOMPRESSED,
			.bFrameIndex			= 4,
			.bmCapabilities			= 0,
			.wWidth				= 480,
			.wHeight			= 272,
			.dwMinBitRate			= FRAME_BITRATE(480, 272, 12, FPS_TO_INTERVAL(30)),
			.dwMaxBitRate			= FRAME_BITRATE(480, 272, 12, FPS_TO_INTERVAL(60)),
			.dwMaxVideoFrameBufferSize	= VIDEO_FRAME_SIZE_NV12(480, 272),
			.dwDefaultFrameInterval		= FPS_TO_INTERVAL(60),
			.bFrameIntervalType		= 2,
			.dwFrameInterval		= {FPS_TO_INTERVAL(60), FPS_TO_INTERVAL(30)},
		},
		(struct UVC_FRAME_UNCOMPRESSED(2)){
			.bLength			= UVC_DT_FRAME_UNCOMPRESSED_SIZE(2),
			.bDescriptorType		= USB_DT_CS_INTERFACE,
			.bDescriptorSubType		= UVC_VS_FRAME_UNCOMPRESSED,
			.bFrameIndex			= 5,
			.bmCapabilities			= 0,
			.wWidth				= 1280,
			.wHeight			= 720,
			.dwMinBitRate			= FRAME_BITRATE(1280, 720, 12, FPS_TO_INTERVAL(20)),
			.dwMaxBitRate			= FRAME_BITRATE(1280, 720, 12, FPS_TO_INTERVAL(30)),
			.dwMaxVideoFrameBufferSize	= VIDEO_FRAME_SIZE_NV12(1280, 720),
			.dwDefaultFrameInterval		= FPS_TO_INTERVAL(30),
			.bFrameIntervalType		= 2,
			.dwFrameInterval		= {FPS_TO_INTERVAL(30), FPS_TO_INTERVAL(20)},
		},
		(struct UVC_FRAME_UNCOMPRESSED(2)){
			.bLength			= UVC_DT_FRAME_UNCOMPRESSED_SIZE(2),
			.bDescriptorType		= USB_DT_CS_INTERFACE,
			.bDescriptorSubType		= UVC_VS_FRAME_UNCOMPRESSED,
			.bFrameIndex			= 6,
			.bmCapabilities			= 0,
			.wWidth				= VIDEO_LIGHT_WIDTH,
			.wHeight			= VIDEO_LIGHT_HEIGHT,
			.dwMinBitRate			= FRAME_BITRATE(VIDEO_LIGHT_WIDTH, VIDEO_LIGHT_HEIGHT, 12, FPS_TO_INTERVAL(30)),
			.dwMaxBitRate			= FRAME_BITRATE(VIDEO_LIGHT_WIDTH, VIDEO_LIGHT_HEIGHT, 12, FPS_TO_INTERVAL(60)),
			.dwMaxVideoFrameBufferSize	= VIDEO_FRAME_SIZE_NV12(VIDEO_LIGHT_WIDTH, VIDEO_LIGHT_HEIGHT),
			.dwDefaultFrameInterval		= FPS_TO_INTERVAL(60),
			.bFrameIntervalType		= 2,
			.dwFrameInterval		= {FPS_TO_INTERVAL(60), FPS_TO_INTERVAL(30)},
		},
	},
	.format_uncompressed_nv12_color_matching = {
		.bLength			= sizeof(video_streaming_descriptors.format_uncompressed_nv12_color_matching),
		.bDescriptorType		= USB_DT_CS_INTERFACE,
		.bDescriptorSubType		= UVC_VS_COLORFORMAT,
		.bColorPrimaries		= 0,
		.bTransferCharacteristics	= 0,
		.bMatrixCoefficients		= 0,
	},
};

/* Endpoint blocks */
static
struct SceUdcdEndpoint endpoints[] = {
	{USB_ENDPOINT_OUT, 0, 0, 0},
	{USB_ENDPOINT_IN, 1, 0, 0},
	{USB_ENDPOINT_IN, 2, 0, 0},
#ifdef VITASTREAM_OBS_USB
	{USB_ENDPOINT_IN, 3, 0, 0},
	{USB_ENDPOINT_IN, 4, 0, 0},
#else
	{USB_ENDPOINT_IN, 3, 0, 0},
	{USB_ENDPOINT_OUT, 4, 0, 0},
	{USB_ENDPOINT_IN, 5, 0, 0},
#endif
};

/* Interface */
static
struct SceUdcdInterface interface = {
	.expectNumber		= -1,
	.interfaceNumber	= 0,
	.numInterfaces		= 4 + EXTRA_INTERFACES
};

/* String descriptors */
static
struct SceUdcdStringDescriptor string_descriptor_product = {
	22,
	USB_DT_STRING,
	{'v', 'i', 't', 'a', 's', 't', 'r', 'e', 'a', 'm'}
};

static
struct SceUdcdStringDescriptor string_descriptor_serial = {
	22,
	USB_DT_STRING,
	{'v', 'i', 't', 'a', 's', 't', 'r', 'e', 'a', 'm'}
};

/* Hi-Speed device descriptor */
static
struct SceUdcdDeviceDescriptor devdesc_hi = {
	USB_DT_DEVICE_SIZE,
	USB_DT_DEVICE,
	VS_BCD_USB,			/* bcdUSB */
	USB_DEVICE_CLASS_MISCELLANEOUS,	/* bDeviceClass (Miscellaneous Device Class)*/
	0x02,				/* bDeviceSubClass (Common Class) */
	0x01,				/* bDeviceProtocol (Interface Association Descriptor) */
	64,				/* bMaxPacketSize0 */
	0,				/* idProduct */
	0,				/* idVendor */
	VS_BCD_DEVICE,			/* bcdDevice */
	0,				/* iManufacturer */
	2,				/* iProduct */
	3,				/* iSerialNumber */
	1				/* bNumConfigurations */
};

/* Hi-Speed endpoint descriptors */
static
struct SceUdcdEndpointDescriptor endpdesc_hi[] = {
	/* Video Streaming endpoints */
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | VIDEO_ENDPOINT_INDEX,
		USB_ENDPOINT_TYPE_BULK,		/* bmAttributes */
		0x200,				/* wMaxPacketSize */
		0x00,				/* bInterval */
		(unsigned char *)audio_interface_association_descriptor,
		sizeof(audio_interface_association_descriptor)
	},
	/* Audio Streaming endpoint */
	{
		USB_DT_ENDPOINT_AUDIO_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | 0x02,		/* logical address; host sees 0x83 */
		UAC_ENDPOINT_ASYNC_ISOCHRONOUS_IN,
		UAC_MAX_PACKET_SIZE,
		0x04,				/* one transaction every 1 ms */
		(unsigned char *)audio_endpoint_descriptors,
		sizeof(audio_endpoint_descriptors)
	},
#ifdef VITASTREAM_OBS_USB
	{USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, USB_ENDPOINT_IN | 1,
	 USB_ENDPOINT_TYPE_INTERRUPT, VS_PACKET, 1, NULL, 0},
	{USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, USB_ENDPOINT_IN | 4,
	 USB_ENDPOINT_TYPE_BULK, 512, 0, NULL, 0},
#else
	/* Serial port */
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | 0x03,
		USB_ENDPOINT_TYPE_INTERRUPT,
		16,				/* wMaxPacketSize */
		0x09,				/* bInterval */
		NULL,
		0
	},
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_OUT | 0x04,
		USB_ENDPOINT_TYPE_BULK,
		0x200,				/* wMaxPacketSize */
		0x00,				/* bInterval */
		NULL,
		0
	},
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | 0x05,
		USB_ENDPOINT_TYPE_BULK,
		0x200,				/* wMaxPacketSize */
		0x00,				/* bInterval */
		NULL,
		0
	},
#endif
	{
		0,
	}
};

/* Hi-Speed interface descriptor */
static
struct SceUdcdInterfaceDescriptor interdesc_hi[] = {
	{	/* Standard Video Control Interface Descriptor */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		CONTROL_INTERFACE,		/* bInterfaceNumber */
		0,				/* bAlternateSetting */
		0,				/* bNumEndpoints */
		USB_CLASS_VIDEO,		/* bInterfaceClass */
		UVC_SC_VIDEOCONTROL,		/* bInterfaceSubClass */
		UVC_PC_PROTOCOL_UNDEFINED,	/* bInterfaceProtocol */
		0,				/* iInterface */
		NULL,				/* endpoints */
		(void *)&video_control_descriptors,
		sizeof(video_control_descriptors)
	},
	{	/* Standard Video Streaming Interface Descriptor */
		/* Alternate setting 0 = Operational Setting */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		STREAM_INTERFACE,		/* bInterfaceNumber */
		0,				/* bAlternateSetting */
		1,				/* bNumEndpoints */
		USB_CLASS_VIDEO,		/* bInterfaceClass */
		UVC_SC_VIDEOSTREAMING,		/* bInterfaceSubClass */
		UVC_PC_PROTOCOL_UNDEFINED,	/* bInterfaceProtocol */
		0,				/* iInterface */
		&endpdesc_hi[0],		/* endpoints */
		(void *)&video_streaming_descriptors,
		sizeof(video_streaming_descriptors)
	},
	{	/* Standard Audio Control Interface Descriptor */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		AUDIO_CONTROL_INTERFACE,
		0,
		0,
		USB_CLASS_AUDIO,
		UAC_SUBCLASS_AUDIOCONTROL,
		0,
		0,
		NULL,
		(unsigned char *)audio_control_descriptors,
		sizeof(audio_control_descriptors)
	},
	{	/* Audio Streaming alternate setting 0: idle */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		AUDIO_STREAM_INTERFACE,
		0,
		0,
		USB_CLASS_AUDIO,
		UAC_SUBCLASS_AUDIOSTREAMING,
		0,
		0,
		NULL,
		NULL,
		0
	},
	{	/* Audio Streaming alternate setting 1: PCM streaming */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		AUDIO_STREAM_INTERFACE,
		1,
		1,
		USB_CLASS_AUDIO,
		UAC_SUBCLASS_AUDIOSTREAMING,
		0,
		0,
		&endpdesc_hi[1],
		(unsigned char *)audio_streaming_descriptors,
		sizeof(audio_streaming_descriptors)
	},
#ifdef VITASTREAM_OBS_USB
	{USB_DT_INTERFACE_SIZE, USB_DT_INTERFACE, VS_INTERFACE, 0, 0,
	 0xff, VS_SUBCLASS, VS_PROTOCOL, 0, NULL, NULL, 0},
	{USB_DT_INTERFACE_SIZE, USB_DT_INTERFACE, VS_INTERFACE, 1, 2,
	 0xff, VS_SUBCLASS, VS_PROTOCOL, 0, &endpdesc_hi[2], NULL, 0},
#else
	{	/* Serial port: communication interface */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		SERIAL_CONTROL_INTERFACE,
		0,
		1,
		0x02,				/* bInterfaceClass: CDC */
		0x02,				/* bInterfaceSubClass: ACM */
		0,
		0,
		&endpdesc_hi[2],
		(unsigned char *)serial_descriptors,
		sizeof(serial_descriptors)
	},
	{	/* Serial port: data interface */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		SERIAL_DATA_INTERFACE,
		0,
		2,
		0x0A,				/* bInterfaceClass: CDC data */
		0,
		0,
		0,
		&endpdesc_hi[3],
		NULL,
		0
	},
#endif
	{
		0
	}
};

/* Hi-Speed settings */
static
struct SceUdcdInterfaceSettings settings_hi[] = {
	{&interdesc_hi[0], 0, 1},
	{&interdesc_hi[1], 0, 1},
	{&interdesc_hi[2], 0, 1},
	{&interdesc_hi[3], 0, 2},
#ifdef VITASTREAM_OBS_USB
	{&interdesc_hi[5], 0, 2},
#else
	{&interdesc_hi[5], 0, 1},
	{&interdesc_hi[6], 0, 1},
#endif
};

#define UAC_CONFIG_DESCRIPTOR_LENGTH					\
	(USB_DT_CONFIG_SIZE + 5 * USB_DT_INTERFACE_SIZE +		\
	 sizeof(interface_association_descriptor) +		\
	 2 * USB_DT_ENDPOINT_SIZE +					\
	 sizeof(video_control_descriptors) +				\
	 sizeof(video_streaming_descriptors) +				\
	 sizeof(audio_interface_association_descriptor) +		\
	 sizeof(audio_control_descriptors) +				\
	 sizeof(audio_streaming_descriptors) +				\
	 sizeof(audio_endpoint_descriptors))

_Static_assert(UAC_CONFIG_DESCRIPTOR_LENGTH == 422 + SERIAL_IAD_BYTES,
	"unexpected source configuration descriptor length");

/* Hi-Speed configuration descriptor */
static
struct SceUdcdConfigDescriptor confdesc_hi = {
	USB_DT_CONFIG_SIZE,
	USB_DT_CONFIG,
	UAC_CONFIG_DESCRIPTOR_LENGTH + EXTRA_DESCRIPTOR_BYTES,
	4 + EXTRA_INTERFACES,	/* bNumInterfaces */
	1,			/* bConfigurationValue */
	0,			/* iConfiguration */
	0x80,			/* bmAttributes */
	250,			/* bMaxPower */
	&settings_hi[0],
	interface_association_descriptor,
	sizeof(interface_association_descriptor)
};

/* Hi-Speed configuration */
static
struct SceUdcdConfiguration config_hi = {
	&confdesc_hi,
	&settings_hi[0],
	&interdesc_hi[0],
	&endpdesc_hi[0]
};

/* Full-Speed device descriptor */
static
struct SceUdcdDeviceDescriptor devdesc_full = {
	USB_DT_DEVICE_SIZE,
	USB_DT_DEVICE,
	VS_BCD_USB,			/* bcdUSB */
	USB_DEVICE_CLASS_MISCELLANEOUS,	/* bDeviceClass (Miscellaneous Device Class)*/
	0x02,				/* bDeviceSubClass (Common Class) */
	0x01,				/* bDeviceProtocol (Interface Association Descriptor) */
	0x40,				/* bMaxPacketSize0 */
	0,				/* idProduct */
	0,				/* idVendor */
	VS_BCD_DEVICE,			/* bcdDevice */
	0,				/* iManufacturer */
	2,				/* iProduct */
	3,				/* iSerialNumber */
	1				/* bNumConfigurations */
};

/* Full-Speed endpoint descriptors */
static
struct SceUdcdEndpointDescriptor endpdesc_full[] = {
	/* Video Streaming endpoints */
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | VIDEO_ENDPOINT_INDEX,
		USB_ENDPOINT_TYPE_BULK,		/* bmAttributes */
		0x40,				/* wMaxPacketSize */
		0x00,				/* bInterval */
		(unsigned char *)audio_interface_association_descriptor,
		sizeof(audio_interface_association_descriptor)
	},
	/* Audio Streaming endpoint */
	{
		USB_DT_ENDPOINT_AUDIO_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | 0x02,		/* logical address; host sees 0x83 */
		UAC_ENDPOINT_ASYNC_ISOCHRONOUS_IN,
		UAC_MAX_PACKET_SIZE,
		0x01,				/* one transaction every 1 ms */
		(unsigned char *)audio_endpoint_descriptors,
		sizeof(audio_endpoint_descriptors)
	},
#ifdef VITASTREAM_OBS_USB
	{USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, USB_ENDPOINT_IN | 1,
	 USB_ENDPOINT_TYPE_INTERRUPT, 64, 1, NULL, 0},
	{USB_DT_ENDPOINT_SIZE, USB_DT_ENDPOINT, USB_ENDPOINT_IN | 4,
	 USB_ENDPOINT_TYPE_BULK, 64, 0, NULL, 0},
#else
	/* Serial port */
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | 0x03,
		USB_ENDPOINT_TYPE_INTERRUPT,
		16,				/* wMaxPacketSize */
		0x10,				/* bInterval */
		NULL,
		0
	},
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_OUT | 0x04,
		USB_ENDPOINT_TYPE_BULK,
		0x40,				/* wMaxPacketSize */
		0x00,				/* bInterval */
		NULL,
		0
	},
	{
		USB_DT_ENDPOINT_SIZE,
		USB_DT_ENDPOINT,
		USB_ENDPOINT_IN | 0x05,
		USB_ENDPOINT_TYPE_BULK,
		0x40,				/* wMaxPacketSize */
		0x00,				/* bInterval */
		NULL,
		0
	},
#endif
	{
		0,
	}
};

/* Full-Speed interface descriptor */
static
struct SceUdcdInterfaceDescriptor interdesc_full[] = {
	{	/* Standard Video Control Interface Descriptor */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		CONTROL_INTERFACE,		/* bInterfaceNumber */
		0,				/* bAlternateSetting */
		0,				/* bNumEndpoints */
		USB_CLASS_VIDEO,		/* bInterfaceClass */
		UVC_SC_VIDEOCONTROL,		/* bInterfaceSubClass */
		UVC_PC_PROTOCOL_UNDEFINED,	/* bInterfaceProtocol */
		0,				/* iInterface */
		NULL,				/* endpoints */
		(void *)&video_control_descriptors,
		sizeof(video_control_descriptors)
	},
	{	/* Standard Video Streaming Interface Descriptor */
		/* Alternate setting 0 = Operational Setting */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		STREAM_INTERFACE,		/* bInterfaceNumber */
		0,				/* bAlternateSetting */
		1,				/* bNumEndpoints */
		USB_CLASS_VIDEO,		/* bInterfaceClass */
		UVC_SC_VIDEOSTREAMING,		/* bInterfaceSubClass */
		UVC_PC_PROTOCOL_UNDEFINED,	/* bInterfaceProtocol */
		0,				/* iInterface */
		&endpdesc_full[0],		/* endpoints */
		(void *)&video_streaming_descriptors,
		sizeof(video_streaming_descriptors)
	},
	{	/* Standard Audio Control Interface Descriptor */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		AUDIO_CONTROL_INTERFACE,
		0,
		0,
		USB_CLASS_AUDIO,
		UAC_SUBCLASS_AUDIOCONTROL,
		0,
		0,
		NULL,
		(unsigned char *)audio_control_descriptors,
		sizeof(audio_control_descriptors)
	},
	{	/* Audio Streaming alternate setting 0: idle */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		AUDIO_STREAM_INTERFACE,
		0,
		0,
		USB_CLASS_AUDIO,
		UAC_SUBCLASS_AUDIOSTREAMING,
		0,
		0,
		NULL,
		NULL,
		0
	},
	{	/* Audio Streaming alternate setting 1: PCM streaming */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		AUDIO_STREAM_INTERFACE,
		1,
		1,
		USB_CLASS_AUDIO,
		UAC_SUBCLASS_AUDIOSTREAMING,
		0,
		0,
		&endpdesc_full[1],
		(unsigned char *)audio_streaming_descriptors,
		sizeof(audio_streaming_descriptors)
	},
#ifdef VITASTREAM_OBS_USB
	{USB_DT_INTERFACE_SIZE, USB_DT_INTERFACE, VS_INTERFACE, 0, 0,
	 0xff, VS_SUBCLASS, VS_PROTOCOL, 0, NULL, NULL, 0},
	{USB_DT_INTERFACE_SIZE, USB_DT_INTERFACE, VS_INTERFACE, 1, 2,
	 0xff, VS_SUBCLASS, VS_PROTOCOL, 0, &endpdesc_full[2], NULL, 0},
#else
	{	/* Serial port: communication interface */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		SERIAL_CONTROL_INTERFACE,
		0,
		1,
		0x02,				/* bInterfaceClass: CDC */
		0x02,				/* bInterfaceSubClass: ACM */
		0,
		0,
		&endpdesc_full[2],
		(unsigned char *)serial_descriptors,
		sizeof(serial_descriptors)
	},
	{	/* Serial port: data interface */
		USB_DT_INTERFACE_SIZE,
		USB_DT_INTERFACE,
		SERIAL_DATA_INTERFACE,
		0,
		2,
		0x0A,				/* bInterfaceClass: CDC data */
		0,
		0,
		0,
		&endpdesc_full[3],
		NULL,
		0
	},
#endif
	{
		0
	}
};

/* Full-Speed settings */
static
struct SceUdcdInterfaceSettings settings_full[] = {
	{&interdesc_full[0], 0, 1},
	{&interdesc_full[1], 0, 1},
	{&interdesc_full[2], 0, 1},
	{&interdesc_full[3], 0, 2},
#ifdef VITASTREAM_OBS_USB
	{&interdesc_full[5], 0, 2},
#else
	{&interdesc_full[5], 0, 1},
	{&interdesc_full[6], 0, 1},
#endif
};

/* Full-Speed configuration descriptor */
static
struct SceUdcdConfigDescriptor confdesc_full = {
	USB_DT_CONFIG_SIZE,
	USB_DT_CONFIG,
	UAC_CONFIG_DESCRIPTOR_LENGTH + EXTRA_DESCRIPTOR_BYTES,
	4 + EXTRA_INTERFACES,	/* bNumInterfaces */
	1,			/* bConfigurationValue */
	0,			/* iConfiguration */
	0x80,			/* bmAttributes */
	250,			/* bMaxPower */
	&settings_full[0],
	interface_association_descriptor,
	sizeof(interface_association_descriptor)
};

/* Full-Speed configuration */
static
struct SceUdcdConfiguration config_full = {
	&confdesc_full,
	&settings_full[0],
	&interdesc_full[0],
	&endpdesc_full[0]
};

#ifdef VITASTREAM_SERIAL
#define UVC_SERIAL_DISABLED_ENDPOINTS 3

static inline void usb_descriptors_disable_serial(void)
{
	interface.numInterfaces = 4;
	devdesc_hi.bcdDevice = 0x0100;
	devdesc_full.bcdDevice = 0x0100;
	endpdesc_hi[1].extraLength = sizeof(audio_endpoint_descriptors) - SERIAL_IAD_BYTES;
	endpdesc_full[1].extraLength = sizeof(audio_endpoint_descriptors) - SERIAL_IAD_BYTES;
	endpdesc_hi[2] = (struct SceUdcdEndpointDescriptor){0};
	endpdesc_full[2] = (struct SceUdcdEndpointDescriptor){0};
	interdesc_hi[5] = (struct SceUdcdInterfaceDescriptor){0};
	interdesc_full[5] = (struct SceUdcdInterfaceDescriptor){0};
	confdesc_hi.wTotalLength = UAC_CONFIG_DESCRIPTOR_LENGTH - SERIAL_IAD_BYTES;
	confdesc_hi.bNumInterfaces = 4;
	confdesc_full.wTotalLength = UAC_CONFIG_DESCRIPTOR_LENGTH - SERIAL_IAD_BYTES;
	confdesc_full.bNumInterfaces = 4;
}
#endif
