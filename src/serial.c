#include <psp2kern/kernel/cpu.h>
#include <stdatomic.h>
#include <string.h>
#include "serial.h"

#define CDC_SET_LINE_CODING	0x20
#define CDC_GET_LINE_CODING	0x21

static SceUdcdEndpoint *out_endpoint;
static SceUdcdEndpoint *in_endpoint;
static atomic_int connected;

/* 115200 8N1. Nothing depends on it, but hosts expect to read it back. */
static unsigned char line_coding[64] __attribute__((aligned(64))) = {
	0x00, 0xC2, 0x01, 0x00, 0, 0, 8
};

void serial_init(SceUdcdEndpoint *out, SceUdcdEndpoint *in)
{
	out_endpoint = out;
	in_endpoint = in;
}

void serial_attach(void)
{
	if (!out_endpoint || !in_endpoint)
		return;
	ksceUdcdClearFIFO(out_endpoint);
	ksceUdcdClearFIFO(in_endpoint);
	connected = 1;
}

void serial_detach(void)
{
	if (!atomic_exchange(&connected, 0))
		return;
	/* Completes the requests of the user of the port. */
	ksceUdcdReqCancelAll(out_endpoint);
	ksceUdcdReqCancelAll(in_endpoint);
}

int serial_process_request(const SceUdcdEP0DeviceRequest *req)
{
	static SceUdcdDeviceRequest request;
	static SceUdcdEndpoint control = {USB_ENDPOINT_OUT, 0, 0, 0};

	if (!out_endpoint || !in_endpoint)
		return 0;

	if (req->bRequest != CDC_SET_LINE_CODING && req->bRequest != CDC_GET_LINE_CODING)
		return 0;

	memset(&request, 0, sizeof(request));
	request.endpoint = &control;
	request.data = line_coding;
	request.size = req->wLength < 7 ? req->wLength : 7;
	if (req->bRequest == CDC_SET_LINE_CODING) {
		ksceKernelDcacheCleanInvalidateRange(line_coding, sizeof(line_coding));
		return ksceUdcdReqRecv(&request);
	}
	ksceKernelDcacheCleanRange(line_coding, sizeof(line_coding));
	return ksceUdcdReqSend(&request);
}

int vitastreamSerialGetEndpoints(SceUdcdEndpoint **out, SceUdcdEndpoint **in)
{
	if (!out_endpoint || !in_endpoint)
		return SCE_UDCD_ERROR_INVALID_ARGUMENT;
	*out = out_endpoint;
	*in = in_endpoint;
	return 0;
}

int vitastreamSerialIsConnected(void)
{
	return connected;
}
