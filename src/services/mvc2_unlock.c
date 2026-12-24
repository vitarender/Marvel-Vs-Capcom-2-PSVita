/* Secret Factor unlock (all characters, colors, stages, and gallery). */
#include <stdint.h>

#include "log.h"
#include "services.h"

#define GAME_PTR 0x298480
#define SYSTEM 0x682e94
#define OPTIONS 0x5d16b4
#define ALL_LO 0xf8ffffffu       /* ids 0-31 but 0x18-0x1a, which no character has */
#define ALL_HI 0x07ffffffu       /* ids 32-58 (the gallery uses 63 for its empty cells) */

static void unlock_all(void)
{
	uint32_t at = *(volatile uint32_t *)(uintptr_t)svc_rt(GAME_PTR);
	uint8_t *g = at ? (uint8_t *)(uintptr_t)*(volatile uint32_t *)(uintptr_t)at : NULL;
	if (!g)
		return;
	*(volatile uint32_t *)(g + 0x30) |= ALL_LO;   /* characters */
	*(volatile uint32_t *)(g + 0x34) |= ALL_HI;
	*(volatile uint32_t *)(g + 0x38) |= ALL_LO;   /* extra colors */
	*(volatile uint32_t *)(g + 0x3c) |= ALL_HI;
	g[0x51] = 1;                                  /* the bonus stage */
	volatile uint8_t *sys = (volatile uint8_t *)(uintptr_t)svc_rt(SYSTEM);
	if (sys[0x2a] < 7)
		sys[0x2a] = 7;                            /* stages */
	volatile uint32_t *opt = (volatile uint32_t *)(uintptr_t)svc_rt(OPTIONS + 0x24);
	opt[0] |= ALL_LO;                             /* artwork */
	opt[1] |= ALL_HI;
}

static void unlock_after(svc_hook *h, uint32_t res[2], uint32_t user)
{
	(void)h;
	(void)res;
	(void)user;
	unlock_all();
}

/* The trampolines re-execute each function's first 8 bytes (none PC-relative). */
SVC_HOOK_CODE(h_1ffc54, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush\t{r8, r10, r11}\n");
SVC_HOOK_CODE(h_1ffab8, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tstr\tr8, [sp, #-4]!\n");

/* FUN_001ffc54: a save copied into the state; FUN_001ffab8: the boot's load
 * (with or without a save). Both run on the PS2 thread only. */
svc_hook h_1ffc54 = {
	.addr = 0x1ffc54, .nreloc = 8, .name = "unlock:applySave", .after = unlock_after,
	.entry = h_1ffc54_entry, .tramp_fn = h_1ffc54_tramp,
};
svc_hook h_1ffab8 = {
	.addr = 0x1ffab8, .nreloc = 8, .name = "unlock:loadSave", .after = unlock_after,
	.entry = h_1ffab8_entry, .tramp_fn = h_1ffab8_tramp,
};

void mvc2_unlock_install(void)
{
	if (svc_switch_file("nounlock")) {
		tlog("unlock: nounlock");
		return;
	}
	if (!svc_code_matches(0x1ffc54, "f0b503af2de9000d89b048f6") || !svc_code_matches(0x1ffab8, "f0b503af4df8048d81b00420")) {
		tlog("unlock: FUN_001ffc54 / FUN_001ffab8 mismatch: nothing unlocked");
		return;
	}
	if (svc_hook_install(&h_1ffc54) == 0 && svc_hook_install(&h_1ffab8) == 0)
		tlog("unlock: all");
}
