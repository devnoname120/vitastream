#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <cfgmgr32.h>
#include <devpkey.h>
#include <libusb.h>
#include "wasapi-clock.h"

struct vs_input {
	IAudioClient *client;
	IAudioCaptureClient *capture;
	struct vs_wasapi_clock clock;
};

/* WinUSB's device node and the USB audio capture endpoint belong to the
 * same physical container. Neither localized names nor defaults identify it. */
static bool same_container(IMMDevice *endpoint, const GUID *container)
{
	IPropertyStore *props;
	if (FAILED(IMMDevice_OpenPropertyStore(endpoint, STGM_READ, &props)))
		return false;
	PROPVARIANT id = {0};
	bool match = SUCCEEDED(IPropertyStore_GetValue(props, &PKEY_Device_ContainerId, &id)) &&
		     id.vt == VT_CLSID && id.puuid && IsEqualGUID(id.puuid, container);
	PropVariantClear(&id);
	IPropertyStore_Release(props);
	return match;
}

static IMMDevice *vita_endpoint(struct libusb_device *usb)
{
	/* libusb 1.0.30 exposes the WinUSB DEVINST for the claimed Vita. */
	DEVINST node = libusb_get_session_data(usb);
	DEVPROPTYPE type;
	GUID container;
	ULONG size = sizeof(container);
	if (CM_Get_DevNode_PropertyW(node, &DEVPKEY_Device_ContainerId, &type,
				    (BYTE *)&container, &size, 0) != CR_SUCCESS ||
	    type != DEVPROP_TYPE_GUID || size != sizeof(container) || IsEqualGUID(&container, &GUID_NULL))
		return NULL;

	IMMDeviceEnumerator *devices;
	if (FAILED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_INPROC_SERVER,
				    &IID_IMMDeviceEnumerator, (void **)&devices)))
		return NULL;
	IMMDeviceCollection *inputs;
	HRESULT hr = IMMDeviceEnumerator_EnumAudioEndpoints(devices, eCapture, DEVICE_STATE_ACTIVE, &inputs);
	IMMDeviceEnumerator_Release(devices);
	if (FAILED(hr))
		return NULL;
	IMMDevice *found = NULL;
	UINT count = 0;
	IMMDeviceCollection_GetCount(inputs, &count);
	for (UINT i = 0; i < count; i++) {
		IMMDevice *endpoint;
		if (FAILED(IMMDeviceCollection_Item(inputs, i, &endpoint)))
			continue;
		if (same_container(endpoint, &container)) {
			found = endpoint;
			break;
		}
		IMMDevice_Release(endpoint);
	}
	IMMDeviceCollection_Release(inputs);
	return found;
}

void vs_input_close(struct vs_input *in)
{
	if (in->client)
		IAudioClient_Stop(in->client);
	if (in->capture)
		IAudioCaptureClient_Release(in->capture);
	if (in->client)
		IAudioClient_Release(in->client);
	bfree(in);
	CoUninitialize();
}

struct vs_input *vs_input_open(struct vs_audio *audio, struct libusb_device *usb)
{
	(void)audio;
	if (FAILED(CoInitializeEx(NULL, COINIT_MULTITHREADED)))
		return NULL;
	IMMDevice *endpoint = vita_endpoint(usb);
	if (!endpoint) {
		CoUninitialize();
		return NULL;
	}

	struct vs_input *in = bzalloc(sizeof(*in));
	HRESULT hr = IMMDevice_Activate(endpoint, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&in->client);
	IMMDevice_Release(endpoint);
	WAVEFORMATEX format = {
		.wFormatTag = WAVE_FORMAT_PCM, .nChannels = 2, .nSamplesPerSec = RATE,
		.nAvgBytesPerSec = RATE * 4, .nBlockAlign = 4, .wBitsPerSample = 16
	};
	if (FAILED(hr) ||
	    FAILED(IAudioClient_Initialize(in->client, AUDCLNT_SHAREMODE_SHARED,
					  AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM, VS_WASAPI_BUFFER_100NS,
					  0, &format, NULL)) ||
	    FAILED(IAudioClient_GetService(in->client, &IID_IAudioCaptureClient, (void **)&in->capture)) ||
	    FAILED(IAudioClient_Start(in->client))) {
		vs_input_close(in);
		return NULL;
	}
	return in;
}

bool vs_input_poll(struct vs_audio *audio)
{
	struct vs_input *in = audio->input;
	IAudioCaptureClient *capture = in->capture;
	for (unsigned i = 0; i < BLOCKS; i++) {
		BYTE *data;
		UINT32 frames;
		DWORD flags;
		UINT64 position, qpc;
		HRESULT hr = IAudioCaptureClient_GetBuffer(capture, &data, &frames, &flags, &position, &qpc);
		if (hr == AUDCLNT_S_BUFFER_EMPTY)
			break;
		if (FAILED(hr))
			return false;
		if (!(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR)) {
			uint64_t start = vs_wasapi_timestamp(&in->clock, position, qpc,
				flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY);
			vs_audio_push(audio, flags & AUDCLNT_BUFFERFLAGS_SILENT ? NULL : data,
				      AUDIO_FORMAT_16BIT, frames, start);
		}
		if (FAILED(IAudioCaptureClient_ReleaseBuffer(capture, frames)))
			return false;
	}
	return true;
}
