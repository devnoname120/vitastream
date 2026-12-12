#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define USB_DT_CONFIG_SIZE 9
typedef struct {
	uint8_t length, type;
	uint16_t wTotalLength;
	uint8_t interfaces, value, string, attributes, power;
	void *extra;
	unsigned int extraLength;
} SceUdcdConfigDescriptor;

static unsigned char interface_association_descriptor[] = {8, 11, 0, 2, 14, 3, 0, 0};
static SceUdcdConfigDescriptor confdesc_hi = {9, 2, 40, 4, 1, 0, 0x80, 250,
	interface_association_descriptor, 8};
static SceUdcdConfigDescriptor confdesc_full = {9, 2, 40, 4, 1, 0, 0x80, 250,
	interface_association_descriptor, 8};
static int native_result, native_calls, flushes;
static unsigned int flushed_length;

static int native_serialize(const SceUdcdConfigDescriptor *source, void *destination)
{
	native_calls++;
	if (native_result < 0)
		return native_result;
	/* Native serialization skips the configuration-level extra bytes. */
	assert(source->extraLength <= (unsigned int)source->wTotalLength - USB_DT_CONFIG_SIZE);
	memset(destination, 0x55, source->wTotalLength - source->extraLength);
	memcpy(destination, source, USB_DT_CONFIG_SIZE);
	return native_result;
}

#define TAI_CONTINUE(type, ref, ...) native_serialize(__VA_ARGS__)
static void ksceKernelDcacheCleanRange(void *address, unsigned int length)
{
	assert(address);
	flushes++;
	flushed_length = length;
}

#include "usb-descriptors.inc"

int main(void)
{
	SceUdcdConfigDescriptor foreign = confdesc_hi;
	SceUdcdConfigDescriptor cloned = confdesc_hi;
	unsigned char foreign_extra[8];
	_Alignas(uintptr_t) unsigned char expected[64], output[64];
	const SceUdcdConfigDescriptor *owned[] = {&confdesc_hi, &confdesc_full, &cloned};
	memcpy(foreign_extra, interface_association_descriptor, 8);
	for (unsigned int i = 0; i < 4; i++) {
		foreign.wTotalLength = i == 1 ? 64 : 32;
		foreign.extra = i == 2 ? foreign_extra : NULL;
		foreign.extraLength = i == 2 ? 8 : 0;
		if (i == 3) {
			foreign.extra = interface_association_descriptor;
			foreign.extraLength = 7;
		}
		memset(expected, 0xA5, sizeof(expected));
		native_serialize(&foreign, expected);
		memset(output, 0xA5, sizeof(output));
		native_calls = flushes = 0;
		assert(uvc_serialize_config_hook(&foreign, output) == 0);
		assert(native_calls == 1 && flushes == 0);
		assert(!memcmp(output, expected, sizeof(output)));
	}
	for (unsigned int i = 0; i < 3; i++) {
		memset(output, 0xA5, sizeof(output));
		native_calls = flushes = 0;
		assert(uvc_serialize_config_hook(owned[i], output) == 0);
		assert(native_calls == 1 && flushes == 1 && flushed_length == 40);
		assert(((SceUdcdConfigDescriptor *)output)->wTotalLength == 40);
		assert(!memcmp(output + 9, interface_association_descriptor, 8));
		for (unsigned int n = 17; n < 40; n++) assert(output[n] == 0x55);
		for (unsigned int n = 40; n < 64; n++) assert(output[n] == 0xA5);
	}
	native_result = -77;
	memset(output, 0xA5, sizeof(output));
	native_calls = flushes = 0;
	assert(uvc_serialize_config_hook(&confdesc_hi, output) == -77);
	assert(native_calls == 1 && flushes == 0);
	for (unsigned int n = 0; n < sizeof(output); n++) assert(output[n] == 0xA5);
	puts("USB descriptors: foreign buffers preserved, both VitaStream speeds retain IAD, native errors preserved");
	return 0;
}
