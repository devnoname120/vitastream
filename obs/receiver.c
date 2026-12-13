#include "assemble.h"
#include <libusb.h>
#include <stdlib.h>
#include <util/platform.h>

struct pipes {
	uint8_t bulk, interrupt, protocol;
};

struct session {
	bool interrupt_first;
	const struct vs_receiver *receiver;
	struct pair frames[DEPTH];
	struct libusb_transfer *reads[2 * DEPTH];
	int wire_length[2]; /* bulk, interrupt */
	unsigned outstanding;
	int error;
	bool closing;
};

static int submit(struct session *s, struct libusb_transfer *t)
{
	int rc = libusb_submit_transfer(t);
	if (rc == 0)
		s->outstanding++;
	return rc;
}

static void LIBUSB_CALL complete(struct libusb_transfer *t)
{
	struct session *s = t->user_data;
	s->outstanding--;
	if (s->closing || s->error)
		return;
	bool interrupt = t->type == LIBUSB_TRANSFER_TYPE_INTERRUPT;
	bool first = interrupt == s->interrupt_first;
	if (t->status != LIBUSB_TRANSFER_COMPLETED || t->actual_length != s->wire_length[interrupt] ||
	    !join_part(s->frames, s->receiver, t->buffer, first ? PREFIX : SUFFIX, t->actual_length)) {
		s->error = t->status == LIBUSB_TRANSFER_NO_DEVICE ? LIBUSB_ERROR_NO_DEVICE :
			t->status == LIBUSB_TRANSFER_TIMED_OUT ? LIBUSB_ERROR_TIMEOUT : LIBUSB_ERROR_IO;
		return;
	}
	s->error = submit(s, t);
}

static bool match(libusb_device *d, struct pipes *pipes)
{
	struct libusb_device_descriptor device;
	struct libusb_config_descriptor *config;
	if (libusb_get_device_speed(d) != LIBUSB_SPEED_HIGH ||
	    libusb_get_device_descriptor(d, &device) || device.idVendor != 0x054c ||
	    device.idProduct != 0x1337 || libusb_get_active_config_descriptor(d, &config))
		return false;

	*pipes = (struct pipes){0};
	for (int i = 0; i < config->bNumInterfaces; i++) {
		const struct libusb_interface *iface = &config->interface[i];
		for (int j = 0; j < iface->num_altsetting; j++) {
			const struct libusb_interface_descriptor *alt = &iface->altsetting[j];
			if (alt->bInterfaceNumber != VS_INTERFACE || alt->bAlternateSetting != 1 ||
			    alt->bInterfaceClass != 0xff || alt->bInterfaceSubClass != VS_SUBCLASS ||
			    (alt->bInterfaceProtocol < 1 || alt->bInterfaceProtocol > VS_PROTOCOL) ||
			    alt->bNumEndpoints != 2)
				continue;
			*pipes = (struct pipes){.protocol = alt->bInterfaceProtocol};
			for (int k = 0; k < 2; k++) {
				const struct libusb_endpoint_descriptor *ep = &alt->endpoint[k];
				if (!(ep->bEndpointAddress & LIBUSB_ENDPOINT_IN))
					continue;
				if (ep->bmAttributes == LIBUSB_TRANSFER_TYPE_BULK && ep->wMaxPacketSize == 512)
					pipes->bulk = ep->bEndpointAddress;
				if (ep->bmAttributes == LIBUSB_TRANSFER_TYPE_INTERRUPT &&
				    ep->wMaxPacketSize == VS_PACKET && ep->bInterval == 1)
					pipes->interrupt = ep->bEndpointAddress;
			}
		}
	}
	libusb_free_config_descriptor(config);
	return pipes->bulk && pipes->interrupt;
}

static int stream(libusb_context *usb, libusb_device_handle *dev, const struct pipes *pipes,
		  const struct vs_receiver *receiver)
{
	struct vs_receiver wire = *receiver;
	if (!vs_wire_mode_valid(wire.mode))
		return LIBUSB_ERROR_INVALID_PARAM;
	/* Versions 1 and 2 always deliver native video every refresh. */
	if (pipes->protocol < 3)
		wire.mode &= VS_OVERDRIVE;
	if (receiver->configure && !receiver->configure(receiver->context, wire.mode))
		return LIBUSB_ERROR_NOT_SUPPORTED;

	struct session *s = calloc(1, sizeof(*s));
	if (!s)
		return LIBUSB_ERROR_NO_MEM;
	s->receiver = &wire;
	/* Protocol 1 sent the trailing 130 packets over interrupt. */
	s->interrupt_first = pipes->protocol >= 2;
	unsigned size = wire.mode & VS_SIZE_MASK;
	s->wire_length[1] = s->interrupt_first ? vs_interrupt_bytes(size) : 130u * VS_PACKET;
	s->wire_length[0] = vs_image_bytes(size) + 2 * sizeof(struct vs_stamp) - s->wire_length[1];
	int capacity[2] = {s->wire_length[0], s->wire_length[1]};
#ifdef _WIN32
	capacity[0] = (capacity[0] + 511) & ~511;
#endif
	int rc = LIBUSB_ERROR_NO_MEM;
	for (int i = 0; i < 2 * DEPTH; i++) {
		struct libusb_transfer *t = s->reads[i] = libusb_alloc_transfer(0);
		if (!t)
			goto done;
		int length = s->wire_length[i % 2];
		uint8_t *data = malloc(capacity[i % 2]);
		if (!data)
			goto done;
		if (i % 2)
			libusb_fill_interrupt_transfer(t, dev, pipes->interrupt, data, length, complete, s, 1500);
		else
			libusb_fill_bulk_transfer(t, dev, pipes->bulk, data, length, complete, s, 1500);
		t->flags |= LIBUSB_TRANSFER_FREE_BUFFER;
	}

	/* Open audio after claiming this Vita, before scheduling video. */
	if (receiver->service)
		receiver->service(receiver->context, libusb_get_device(dev));
	if (!receiver->running(receiver->context)) {
		rc = 0;
		goto done;
	}
	/* Negotiate lengths while idle so the first frame uses the new mode. */
	if (pipes->protocol >= 3) {
		rc = libusb_control_transfer(dev, 0x21, VS_SET_MODE, wire.mode, VS_INTERFACE, NULL, 0, 500);
		if (rc < 0)
			goto done;
	}
	rc = libusb_set_interface_alt_setting(dev, VS_INTERFACE, 1);
	if (rc)
		goto done;
#ifdef _WIN32
	/* Let WinUSB queue reads at the controller. RAW_IO requires whole
	 * packets. The final short bulk packet still terminates each image,
	 * so only the request capacity changes. Validate the original length
	 * in complete(). Keep normal reads if the pipe cannot use RAW_IO. */
	for (int i = 0; i < 2; i++) {
		uint8_t ep = s->reads[i]->endpoint;
		if (libusb_endpoint_supports_raw_io(dev, ep) == 1 &&
		    libusb_get_max_raw_io_transfer_size(dev, ep) >= capacity[i] &&
		    !libusb_endpoint_set_raw_io(dev, ep, 1)) {
			for (int j = i; j < 2 * DEPTH; j += 2)
				s->reads[j]->length = capacity[i];
		}
	}
#endif
	/* Old firmware can ignore this request. Only a device stamp confirms
	 * that the panel timing actually changed. */
	if (pipes->protocol < 3 && (wire.mode & VS_OVERDRIVE))
		libusb_control_transfer(dev, 0x21, VS_REQUEST_60, 60, VS_INTERFACE, NULL, 0, 250);
	for (int i = 0; i < 2 * DEPTH && !s->error; i++)
		s->error = submit(s, s->reads[i]);
	/* Alternate 1 starts with both overrides clear. Output changes use
	 * the control pipe without restarting video or reopening audio. */
	unsigned applied = 0;
	uint64_t retry_at = 0;
	while (!s->error && receiver->running(receiver->context)) {
		if (receiver->outputs && pipes->protocol >= 3) {
			unsigned wanted = receiver->outputs(receiver->context);
			if (wanted != applied && os_gettime_ns() >= retry_at) {
				int result = libusb_control_transfer(dev, 0x21, VS_SET_OUTPUTS,
					wanted, VS_INTERFACE, NULL, 0, 250);
				if (!result)
					applied = wanted;
				else
					retry_at = os_gettime_ns() + 1000000000ULL;
			}
		}
		if (receiver->service)
			receiver->service(receiver->context, libusb_get_device(dev));
		struct timeval tv = {0, 5000};
		rc = libusb_handle_events_timeout(usb, &tv);
		if (rc < 0 && rc != LIBUSB_ERROR_INTERRUPTED)
			s->error = rc;
	}
	s->closing = true;
	/* Stop scheduling frames while both pipes can still drain. Give the
	 * last pair two refresh periods before aborting outstanding reads. */
	if (!s->error && libusb_control_transfer(dev, 0x21, VS_DRAIN, 0, VS_INTERFACE,
	                                         NULL, 0, 250) == 0) {
		uint64_t until = os_gettime_ns() + 35000000;
		while (s->outstanding && os_gettime_ns() < until) {
			struct timeval tv = {0, 5000};
			if (libusb_handle_events_timeout(usb, &tv) < 0)
				break;
		}
	}
	for (int i = 0; i < 2 * DEPTH; i++)
		libusb_cancel_transfer(s->reads[i]);
	while (s->outstanding)
		libusb_handle_events(usb);
	rc = libusb_set_interface_alt_setting(dev, VS_INTERFACE, 0);
	if (s->error)
		rc = s->error;
done:
	for (int i = 0; i < 2 * DEPTH; i++)
		if (s->reads[i])
			libusb_free_transfer(s->reads[i]);
	free(s);
	return rc;
}

int vs_receive(const struct vs_receiver *receiver)
{
	libusb_context *usb;
	int rc = libusb_init(&usb);
	if (rc < 0)
		return rc;
	libusb_device **devices;
	ssize_t count = libusb_get_device_list(usb, &devices);
	rc = count < 0 ? (int)count : LIBUSB_ERROR_NO_DEVICE;
	for (ssize_t i = 0; i < count; i++) {
		struct pipes pipes;
		if (!match(devices[i], &pipes))
			continue;
		libusb_device_handle *dev;
		rc = libusb_open(devices[i], &dev);
		if (rc)
			break;
		rc = libusb_claim_interface(dev, VS_INTERFACE);
		if (!rc) {
			rc = stream(usb, dev, &pipes, receiver);
			libusb_release_interface(dev, VS_INTERFACE);
		}
		libusb_close(dev);
		break;
	}
	if (count >= 0)
		libusb_free_device_list(devices, 1);
	libusb_exit(usb);
	return rc;
}
