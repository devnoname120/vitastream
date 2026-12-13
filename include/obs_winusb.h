#ifndef VITASTREAM_OBS_WINUSB_H
#define VITASTREAM_OBS_WINUSB_H

#include "obs_usb.h"

/* SceUdcd reserves string 0xee for its MTP driver. Advertise Microsoft OS
 * 2.0 through BOS instead. Both requests reach the regular EP0 callback.
 * Keep the device revision distinct from the old, cached USB 2.00 layout. */
#define VS_BCD_USB 0x0210
#define VS_BCD_DEVICE 0x0102
#define VS_MS_VENDOR_CODE 0x57
#define VS_INTERFACE_GUID u"{77FF1F3B-5F2E-40D9-B0A9-5DCB27A43F02}\0"

/* Vita is little endian. Each field is a USB wire field, with no padding
 * between descriptors. REG_MULTI_SZ ends with two UTF-16 zeroes. */
static const struct __attribute__((packed)) {
	uint16_t set_length, set_type;
	uint32_t windows;
	uint16_t total;
	uint16_t config_length, config_type;
	uint8_t config_index, reserved;
	uint16_t config_total;
	uint16_t function_length, function_type;
	uint8_t first_interface, function_reserved;
	uint16_t function_total;
	uint16_t id_length, id_type;
	char id[8], sub_id[8];
	uint16_t prop_length, prop_type, data_type, name_bytes;
	uint16_t name[21];
	uint16_t data_bytes;
	uint16_t guid[40];
} vs_ms_os_20 __attribute__((aligned(64))) = {
	10, 0, 0x06030000, sizeof(vs_ms_os_20),
	8, 1, 0, 0, sizeof(vs_ms_os_20) - 10,
	8, 2, VS_INTERFACE, 0, sizeof(vs_ms_os_20) - 18,
	20, 3, "WINUSB", {0},
	sizeof(vs_ms_os_20) - 46, 4, 7, sizeof(vs_ms_os_20.name), u"DeviceInterfaceGUIDs",
	sizeof(vs_ms_os_20.guid), VS_INTERFACE_GUID
};
_Static_assert(sizeof(vs_ms_os_20) == 178, "bad MS OS 2.0 descriptor size");

static const uint8_t vs_bos[] __attribute__((aligned(64))) = {
	5, 15, 33, 0, 1, /* BOS, one platform capability */
	28, 16, 5, 0,
	0xdf, 0x60, 0xdd, 0xd8, 0x89, 0x45, 0xc7, 0x4c,
	0x9c, 0xd2, 0x65, 0x9d, 0x9e, 0x64, 0x8a, 0x9f,
	0, 0, 3, 6, /* Windows 8.1 and later */
	sizeof(vs_ms_os_20), 0, VS_MS_VENDOR_CODE, 0
};
_Static_assert(sizeof(vs_bos) == 33, "bad BOS size");

/* USB 2.0 hubs that omit BOS use the OS 1.0 queries. Only interface 4
 * has a compatible ID. The webcam and audio retain their class drivers. */
static const uint8_t vs_ms_string[] __attribute__((aligned(64))) = {
	18, 3, 'M',0, 'S',0, 'F',0, 'T',0, '1',0, '0',0, '0',0, VS_MS_VENDOR_CODE, 0
};
static const uint8_t vs_ms_compat_id[40] __attribute__((aligned(64))) = {
	40,0,0,0, 0,1, 4,0, 1,0,0,0,0,0,0,0,
	VS_INTERFACE, 1, 'W','I','N','U','S','B'
};
static const struct __attribute__((packed)) {
	uint32_t total;
	uint16_t version, index, count;
	uint32_t size, type;
	uint16_t name_bytes, name[21];
	uint32_t data_bytes;
	uint16_t guid[40];
} vs_ms_properties __attribute__((aligned(64))) = {
	sizeof(vs_ms_properties), 0x0100, 5, 1,
	sizeof(vs_ms_properties) - 10, 7, sizeof(vs_ms_properties.name),
	u"DeviceInterfaceGUIDs", sizeof(vs_ms_properties.guid), VS_INTERFACE_GUID
};
_Static_assert(sizeof(vs_ms_properties) == 146, "bad MS OS 1.0 property size");

static inline int vs_ms_legacy_query(unsigned type, unsigned request, unsigned value, unsigned index)
{
	return (type == 0x80 && request == 6 && value == 0x03ee && !index) ||
	       (type == 0xc1 && request == VS_MS_VENDOR_CODE && value == VS_INTERFACE && index == 5);
}

static inline int vs_winusb_request(unsigned type, unsigned request, unsigned value,
				    unsigned index, unsigned length,
				    int (*send)(const void *, unsigned))
{
	if (!length)
		return -1;
	if (type == 0x80 && request == 6 && value == 0x0f00 && !index)
		return send(vs_bos, length < sizeof(vs_bos) ? length : sizeof(vs_bos));
	if (type == 0xc0 && request == VS_MS_VENDOR_CODE && !value && index == 7)
		return send(&vs_ms_os_20, length < sizeof(vs_ms_os_20) ? length : sizeof(vs_ms_os_20));
	if (type == 0xc0 && request == 6 && value == 0x03ee && !index)
		return send(vs_ms_string, length < sizeof(vs_ms_string) ? length : sizeof(vs_ms_string));
	if (type == 0xc0 && request == VS_MS_VENDOR_CODE && !value && index == 4)
		return send(vs_ms_compat_id, length < sizeof(vs_ms_compat_id) ? length : sizeof(vs_ms_compat_id));
	if (type == 0xc0 && request == VS_MS_VENDOR_CODE && value == VS_INTERFACE && index == 5)
		return send(&vs_ms_properties, length < sizeof(vs_ms_properties) ? length : sizeof(vs_ms_properties));
	return -1;
}

#endif
