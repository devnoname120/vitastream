#ifndef VITASTREAM_PANEL_TIMING_H
#define VITASTREAM_PANEL_TIMING_H

#include <stdint.h>

/* Hardware totals include blanking. The active area always stays 960x544. */
struct vs_panel {
	uint32_t offset, divisor;
	uint32_t mode[14];
};

static const struct vs_panel vs_panels[] = {
	{0x8d14, 1101, {5, 2243100, 0, 0, 0, 1050, 594, 0, 20, 66, 4, 4, 4, 42}},
	{0x8c24, 1269, {4, 2356363, 0, 0, 0, 1120, 585, 0, 136, 4, 20, 4, 4, 33}},
};

static inline int vs_panel_matches(const struct vs_panel *p, const uint32_t *words)
{
	/* Word 2 is the relocated PHY timing pointer. */
	for (unsigned i = 0; i < 14; i++)
		if (i != 2 && p->mode[i] != words[i])
			return 0;
	return 1;
}

/* Two lanes at 24 bpp use three timing counts per pixel. */
enum { VS_H_TRIM = 2, VS_COUNTS_PER_PIXEL = 3 };

static inline uint32_t vs_line_counts(const struct vs_panel *p, int fast)
{
	return (p->mode[5] - (fast ? VS_H_TRIM : 0)) * VS_COUNTS_PER_PIXEL;
}

void vs_panel_init(void);
int vs_panel_update(int enable);
int vs_panel_active(void);
int vs_panel_term(void);

#endif
