#pragma once

#include "receiver.h"
#include <string.h>

/* Keep both host pipes primed independently. Endpoint completions can arrive
 * in either order and cancellation may leave an unmatched half. */
enum { DEPTH = 4, PREFIX = 1, SUFFIX = 2 };

struct pair {
	struct vs_stamp stamp;
	unsigned parts;
	size_t split;
	uint8_t pixels[VS_IMAGE_BYTES];
};

static inline bool join_part(struct pair frames[DEPTH], const struct vs_receiver *receiver,
			     const uint8_t *bytes, unsigned part, size_t length)
{
	struct vs_stamp stamp;
	if (!vs_wire_mode_valid(receiver->mode))
		return false;
	size_t image_bytes = vs_image_bytes(receiver->mode & VS_SIZE_MASK);
	if ((part != PREFIX && part != SUFFIX) || length <= sizeof(stamp) ||
	    length > image_bytes + sizeof(stamp))
		return false;
	size_t payload = length - sizeof(stamp);
	size_t split = part == PREFIX ? payload : image_bytes - payload;
	if (part == PREFIX)
		memcpy(&stamp, bytes, sizeof(stamp));
	else
		memcpy(&stamp, bytes + payload, sizeof(stamp));
	if (stamp.magic != VS_MAGIC)
		return false;

	struct pair *p = &frames[stamp.sequence % DEPTH];
	if (p->parts && ((p->parts & part) || split != p->split ||
			 memcmp(&p->stamp, &stamp, sizeof(stamp))))
		return false;
	p->stamp = stamp;
	p->split = split;
	if (part == PREFIX)
		memcpy(p->pixels, bytes + sizeof(stamp), split);
	else
		memcpy(p->pixels + split, bytes, image_bytes - split);
	p->parts |= part;
	if (p->parts == (PREFIX | SUFFIX)) {
		receiver->frame(receiver->context, &p->stamp, p->pixels);
		p->parts = 0;
	}
	return true;
}
