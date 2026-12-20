#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <psp2kern/udcd.h>
#include <psp2kern/kernel/cpu.h>
#include "serial.h"

#define USB_CTRLTYPE_TYPE_CLASS 0x20
#define USB_DT_DEVICE 0x01
#define USB_DT_CONFIG 0x02
#define USB_DT_STRING 0x03
#define USB_DT_INTERFACE 0x04
#define USB_DT_ENDPOINT 0x05
#define USB_DT_DEVICE_SIZE 18
#define USB_DT_CONFIG_SIZE 9
#define USB_DT_INTERFACE_SIZE 9
#define USB_DT_ENDPOINT_SIZE 7
#define USB_DT_ENDPOINT_AUDIO_SIZE 9
#define USB_DEVICE_CLASS_MISCELLANEOUS 0xEF
#define USB_CLASS_AUDIO 0x01
#define USB_CLASS_VIDEO 0x0E
#define USB_ENDPOINT_TYPE_BULK 0x02
#define USB_ENDPOINT_TYPE_INTERRUPT 0x03

struct SceUdcdEndpointDescriptor {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bEndpointAddress;
	uint8_t bmAttributes;
	uint16_t wMaxPacketSize;
	uint8_t bInterval;
	unsigned char *extra;
	int extraLength;
};

struct SceUdcdInterfaceDescriptor {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint8_t bInterfaceNumber;
	uint8_t bAlternateSetting;
	uint8_t bNumEndpoints;
	uint8_t bInterfaceClass;
	uint8_t bInterfaceSubClass;
	uint8_t bInterfaceProtocol;
	uint8_t iInterface;
	struct SceUdcdEndpointDescriptor *endpoints;
	unsigned char *extra;
	int extraLength;
};

struct SceUdcdInterfaceSettings {
	struct SceUdcdInterfaceDescriptor *descriptors;
	unsigned int alternateSetting;
	unsigned int numDescriptors;
};

struct SceUdcdConfigDescriptor {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t wTotalLength;
	uint8_t bNumInterfaces;
	uint8_t bConfigurationValue;
	uint8_t iConfiguration;
	uint8_t bmAttributes;
	uint8_t bMaxPower;
	struct SceUdcdInterfaceSettings *settings;
	unsigned char *extra;
	int extraLength;
};

struct SceUdcdConfiguration {
	struct SceUdcdConfigDescriptor *configDescriptors;
	struct SceUdcdInterfaceSettings *settings;
	struct SceUdcdInterfaceDescriptor *interDescriptors;
	struct SceUdcdEndpointDescriptor *endpDescriptors;
};

struct SceUdcdDeviceDescriptor {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t bcdUSB;
	uint8_t bDeviceClass;
	uint8_t bDeviceSubClass;
	uint8_t bDeviceProtocol;
	uint8_t bMaxPacketSize0;
	uint16_t idVendor;
	uint16_t idProduct;
	uint16_t bcdDevice;
	uint8_t iManufacturer;
	uint8_t iProduct;
	uint8_t iSerialNumber;
	uint8_t bNumConfigurations;
};

struct SceUdcdInterface {
	int expectNumber;
	int interfaceNumber;
	int numInterfaces;
};

struct SceUdcdStringDescriptor {
	uint8_t bLength;
	uint8_t bDescriptorType;
	uint16_t bString[32];
};

#include "usb_descriptors.h"

static struct {
	int clears, cancels, sends, recvs, dcache_clean, dcache_clean_inv;
	SceUdcdEndpoint *cleared[4];
	SceUdcdEndpoint *canceled[4];
	int last_size;
	unsigned char last_data[7];
} mock;

void ksceKernelDcacheCleanRange(void *ptr, size_t len)
{
	assert(ptr && len > 0);
	mock.dcache_clean++;
}

void ksceKernelDcacheCleanInvalidateRange(void *ptr, size_t len)
{
	assert(ptr && len > 0);
	mock.dcache_clean_inv++;
}

int ksceUdcdClearFIFO(SceUdcdEndpoint *endpoint)
{
	assert(endpoint && mock.clears < 4);
	mock.cleared[mock.clears++] = endpoint;
	return 0;
}

int ksceUdcdReqCancelAll(SceUdcdEndpoint *endpoint)
{
	assert(endpoint && mock.cancels < 4);
	mock.canceled[mock.cancels++] = endpoint;
	return 0;
}

int ksceUdcdReqSend(SceUdcdDeviceRequest *req)
{
	assert(req && req->endpoint && req->data && req->size <= 7);
	mock.sends++;
	mock.last_size = req->size;
	memcpy(mock.last_data, req->data, (size_t)req->size);
	return 0;
}

int ksceUdcdReqRecv(SceUdcdDeviceRequest *req)
{
	assert(req && req->endpoint && req->data && req->size <= 7);
	mock.recvs++;
	mock.last_size = req->size;
	return 0;
}

static void test_descriptors_enabled_by_default(void)
{
	(void)string_descriptor_product;
	(void)string_descriptor_serial;
	(void)config_hi;
	(void)config_full;
	assert(sizeof(endpoints) / sizeof(endpoints[0]) == 6);
	assert(interface.numInterfaces == 6);
	assert(devdesc_hi.bcdDevice == 0x0101 && devdesc_full.bcdDevice == 0x0101);
	assert(confdesc_hi.bNumInterfaces == 6 && confdesc_full.bNumInterfaces == 6);
	assert(confdesc_hi.wTotalLength == 488 && confdesc_full.wTotalLength == 488);
	assert(endpdesc_hi[1].extraLength == 17 && endpdesc_full[1].extraLength == 17);
	assert(interdesc_hi[5].bInterfaceClass == 0x02 && interdesc_hi[6].bInterfaceClass == 0x0A);
	assert(interdesc_full[5].bInterfaceClass == 0x02 && interdesc_full[6].bInterfaceClass == 0x0A);
	assert(endpdesc_hi[2].bLength == USB_DT_ENDPOINT_SIZE);
	assert(endpdesc_full[2].bLength == USB_DT_ENDPOINT_SIZE);
}

static void test_descriptors_disabled(void)
{
	usb_descriptors_disable_serial();
	assert(UVC_SERIAL_DISABLED_ENDPOINTS == 3);
	assert(interface.numInterfaces == 4);
	assert(devdesc_hi.bcdDevice == 0x0100 && devdesc_full.bcdDevice == 0x0100);
	assert(confdesc_hi.bNumInterfaces == 4 && confdesc_full.bNumInterfaces == 4);
	assert(confdesc_hi.wTotalLength == 422 && confdesc_full.wTotalLength == 422);
	assert(endpdesc_hi[1].extraLength == 9 && endpdesc_full[1].extraLength == 9);
	assert(endpdesc_hi[2].bLength == 0 && endpdesc_full[2].bLength == 0);
	assert(interdesc_hi[5].bLength == 0 && interdesc_full[5].bLength == 0);
	/* Video and audio interfaces and endpoints remain intact. */
	assert(interdesc_hi[0].bInterfaceClass == USB_CLASS_VIDEO);
	assert(interdesc_hi[1].bInterfaceClass == USB_CLASS_VIDEO && interdesc_hi[1].endpoints == &endpdesc_hi[0]);
	assert(interdesc_hi[2].bInterfaceClass == USB_CLASS_AUDIO);
	assert(interdesc_hi[4].bInterfaceClass == USB_CLASS_AUDIO && interdesc_hi[4].endpoints == &endpdesc_hi[1]);
	assert(interdesc_full[1].endpoints == &endpdesc_full[0]);
	assert(interdesc_full[4].endpoints == &endpdesc_full[1]);
}

static void test_serial_lifecycle(void)
{
	SceUdcdEndpoint *out = NULL, *in = NULL;
	SceUdcdEP0DeviceRequest get_coding = {0xA1, 0x21, 0, SERIAL_CONTROL_INTERFACE, 7};
	SceUdcdEP0DeviceRequest set_coding = {0x21, 0x20, 0, SERIAL_CONTROL_INTERFACE, 16};
	SceUdcdEP0DeviceRequest other_req = {0x21, 0x22, 0, SERIAL_CONTROL_INTERFACE, 0};

	/* Before init / when disabled: no endpoints exported, callbacks are no-ops. */
	assert(vitastreamSerialGetEndpoints(&out, &in) == SCE_UDCD_ERROR_INVALID_ARGUMENT);
	assert(!vitastreamSerialIsConnected());
	serial_attach();
	assert(!vitastreamSerialIsConnected() && !mock.clears);
	assert(serial_process_request(&get_coding) == 0 && !mock.sends);
	serial_detach();
	assert(!mock.cancels);

	/* Enabled (default): endpoints exported, attach/requests/detach work. */
	serial_init(&endpoints[4], &endpoints[5]);
	assert(vitastreamSerialGetEndpoints(&out, &in) == 0);
	assert(out == &endpoints[4] && in == &endpoints[5]);
	serial_attach();
	assert(vitastreamSerialIsConnected() == 1 && mock.clears == 2);
	assert(mock.cleared[0] == &endpoints[4] && mock.cleared[1] == &endpoints[5]);
	assert(serial_process_request(&get_coding) == 0 && mock.sends == 1 && mock.last_size == 7);
	assert(mock.last_data[0] == 0x00 && mock.last_data[1] == 0xC2 && mock.last_data[2] == 0x01);
	assert(serial_process_request(&set_coding) == 0 && mock.recvs == 1 && mock.last_size == 7);
	assert(serial_process_request(&other_req) == 0 && mock.sends == 1 && mock.recvs == 1);
	serial_detach();
	assert(!vitastreamSerialIsConnected() && mock.cancels == 2);
	assert(mock.canceled[0] == &endpoints[4] && mock.canceled[1] == &endpoints[5]);
	serial_detach();
	assert(mock.cancels == 2);

	/* Disabled via serial=off: clears endpoints and suppresses attach/requests. */
	memset(&mock, 0, sizeof(mock));
	serial_init(NULL, NULL);
	assert(vitastreamSerialGetEndpoints(&out, &in) == SCE_UDCD_ERROR_INVALID_ARGUMENT);
	serial_attach();
	assert(!vitastreamSerialIsConnected() && !mock.clears);
	assert(serial_process_request(&get_coding) == 0 && !mock.sends);
	assert(serial_process_request(&set_coding) == 0 && !mock.recvs);
	serial_detach();
	assert(!mock.cancels);
}

int main(void)
{
	test_descriptors_enabled_by_default();
	test_descriptors_disabled();
	test_serial_lifecycle();
	puts("serial: enabled default, serial=off descriptor omission and endpoint lifecycle passed");
	return 0;
}
