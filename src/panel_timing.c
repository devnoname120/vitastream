#include <psp2kern/display.h>
#include <psp2kern/kernel/suspend.h>
#include <psp2kern/kernel/sysmem.h>
#include <psp2kern/kernel/threadmgr.h>
#include <psp2kern/kernel/threadmgr/mutex.h>
#include <taihen.h>
#include <stdatomic.h>
#include "panel_timing.h"

int module_get_offset(SceUID, SceUID, int, size_t, uintptr_t *);
int module_get_export_func(SceUID, const char *, uint32_t, uint32_t, uintptr_t *);
int ksceKernelUnregisterSysEventHandler(SceUID uid);

typedef int (*SetRatio)(unsigned, uint32_t, uint32_t);
static SetRatio set_ratio;
static SceUID mutex = -1, handler = -1;
static const struct vs_panel *panel;
static volatile uint32_t *regs;
enum {
	DSI_HTOTAL = 0x08 / 4, DSI_VTOTAL = 0x0c / 4,
	DSI_HACTIVE = 0x14 / 4, DSI_VSYNC = 0x30 / 4
};
static atomic_int active;
static int suspended;

/* Retail Lowio revisions with identical DSI code, table and context layout. */
static int supported(uint32_t nid)
{
	static const uint32_t ids[] = {
		0x17e0d8df, 0x59d79fc7, 0xed3a5faf, 0xee520dfd,
		0xcc7c31df, 0x9e2683bd, 0xecead678, 0xc0ba6367,
		0x42f6e310, 0xa33f12de, 0x71e9463b, 0xc8f7388b
	};
	for (unsigned i = 0; i < sizeof(ids) / sizeof(*ids); i++)
		if (nid == ids[i])
			return 1;
	return 0;
}

/* Only the internal, active, unmodified primary panel is eligible. The two
 * counters in SceLowio's DSI context must both still use the stock area. */
static const struct vs_panel *identify(void)
{
	tai_module_info_t module = {0};
	uintptr_t base, end, ctx, ratio;
	module.size = sizeof(module);
	if (ksceDisplayGetPrimaryHead() != 0 ||
	    taiGetModuleInfoForKernel(KERNEL_PID, "SceLowio", &module) < 0 ||
	    !supported(module.module_nid) ||
	    module_get_offset(KERNEL_PID, module.modid, 0, 0, &base) < 0 ||
	    module_get_offset(KERNEL_PID, module.modid, 0, 0x8d4c, &end) < 0 ||
	    !base || end - base != 0x8d4c ||
	    module_get_offset(KERNEL_PID, module.modid, 1, 0x2c8, &ctx) < 0 ||
	    module_get_offset(KERNEL_PID, module.modid, 1, 0x2e8, &end) < 0 ||
	    !ctx || end - ctx != 0x20 ||
	    module_get_export_func(KERNEL_PID, "SceLowio", 0xec897883, 0x8610b795, &ratio) < 0 ||
	    ratio != base + 0x4301)
		return NULL;

	const volatile uint32_t *head = (const volatile uint32_t *)ctx;
	if (head[3] != 0 || head[5] != 1)
		return NULL;
	for (unsigned i = 0; i < sizeof(vs_panels) / sizeof(*vs_panels); i++) {
		const struct vs_panel *p = &vs_panels[i];
		uint32_t area = p->mode[5] * p->mode[6];
		if (head[4] == base + p->offset && head[6] == area && head[7] == area &&
		    vs_panel_matches(p, (const uint32_t *)(base + p->offset))) {
			uintptr_t physical;
			if (!head[0] || (head[0] & 4095u) ||
			    ksceKernelGetPaddr((void *)head[0], &physical) < 0 ||
			    physical != 0xe5050000u)
				return NULL;
			volatile uint32_t *r = (volatile uint32_t *)head[0];
			uint32_t line = vs_line_counts(p, 0);
			if (r[DSI_HTOTAL] != line || r[DSI_VTOTAL] != p->mode[6] ||
			    r[DSI_VSYNC] != ((p->mode[12] << 16) | line) ||
			    (r[DSI_HACTIVE] & 0xffffu) >= vs_line_counts(p, 1))
				return NULL;
			set_ratio = (SetRatio)ratio;
			regs = r;
			return p;
		}
	}
	return NULL;
}

/* The panel program loaded at link startup emits a fixed number of
 * blank lines. Never shorten that sequence. Trim two pixels of unused
 * horizontal front porch instead and keep the VSYNC endpoint in range. */
static void set_line(int fast)
{
	uint32_t line = vs_line_counts(panel, fast);
	uint32_t sync = (panel->mode[12] << 16) | line;
	if (fast) {
		regs[DSI_VSYNC] = sync;
		regs[DSI_HTOTAL] = line;
	} else {
		regs[DSI_HTOTAL] = line;
		regs[DSI_VSYNC] = sync;
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

static int restore(void)
{
	if (!panel)
		return 0;
	set_line(0);
	if (set_ratio(0, 1, 1) < 0)
		return -1;
	panel = NULL;
	active = 0;
	return 0;
}

static int start(void)
{
	panel = identify();
	if (!panel)
		return -1;

	/* The DSI driver accumulates fractions of a line using the original
	 * cached frame size. Choose a ratio for (H - 2) * (V + fraction)
	 * equal to H * V * 1000/1001. The interrupt only adds blank lines. */
	uint32_t d = panel->divisor;
	if (set_ratio(0, d + 1, d) < 0) {
		panel = NULL;
		return -1;
	}
	set_line(1);
	if (regs[DSI_HTOTAL] != vs_line_counts(panel, 1)) {
		restore();
		return -1;
	}
	active = 1;
	return 0;
}

/* Restore before the power manager stops DSI. Resume reconstructs the
 * timing context from the stock table. A new USB session can opt in again. */
static int power_event(int resume, int event, void *args, void *opt)
{
	(void)args;
	(void)opt;
	if ((!resume && event == 0x102) || (resume && event == 0x100000)) {
		if (ksceKernelLockMutex(mutex, 1, NULL) >= 0) {
			suspended = !resume;
			if (suspended)
				restore();
			ksceKernelUnlockMutex(mutex, 1);
		}
	}
	return 0;
}

void vs_panel_init(void)
{
	mutex = ksceKernelCreateMutex("vs_panel", 0, 0, NULL);
	if (mutex >= 0)
		handler = ksceKernelRegisterSysEventHandler("vs_panel", power_event, NULL);
}

int vs_panel_active(void)
{
	return atomic_load(&active);
}

int vs_panel_update(int enable)
{
	if (handler < 0)
		return enable ? -1 : 0;
	if (ksceKernelLockMutex(mutex, 1, NULL) < 0)
		return -1;
	int ret = 0;
	if (!enable)
		ret = restore();
	else if (suspended)
		ret = -1;
	else if (!active)
		ret = start();
	ksceKernelUnlockMutex(mutex, 1);
	return ret;
}

int vs_panel_term(void)
{
	if (vs_panel_update(0) < 0)
		return -1;
	if (handler >= 0 && ksceKernelUnregisterSysEventHandler(handler) < 0)
		return -1;
	handler = -1;
	if (mutex >= 0)
		ksceKernelDeleteMutex(mutex);
	mutex = -1;
	return 0;
}
