/* Fast texture residency lookup table. */
#include <stdint.h>

#include "log.h"
#include "services.h"

#define TEXTAB_SLOT 0x2983c0   /* holds 0x57d9cc: the texture records, 0x40 each */
#define CLUTAB_SLOT 0x2983a4   /* holds 0x579530: the CLUT records, 0x40 each */
#define HEAD_SLOT 0x298394     /* holds 0x5911f4: the resident list's head */
#define TEXTAB 0x57d9cc
#define CLUTAB 0x579530
#define HEAD 0x5911f4
#define NTEX 0x300
#define NCLUT 0x100
#define MAX_N 32               /* the handles at S+0xf0: 32 words */

static uint32_t rt_textab, rt_clutab, rt_head;
static uint32_t hint_tex[NTEX], hint_clut[NCLUT];

static inline uint32_t ld32(uint32_t a)
{
	return *(const uint32_t *)(uintptr_t)a;
}

static uint32_t find_node(uint32_t rec)
{
	for (uint32_t node = ld32(rt_head); node;) {
		const uint32_t *p = (const uint32_t *)(uintptr_t)node;
		uint32_t held = p[2], next = p[1];
		if (held == rec)
			return node;
		node = next;
	}
	return 0;
}

static inline __attribute__((always_inline)) int resident(uint32_t rec, uint32_t *hint)
{
	uint32_t node = *hint;
	if (node && ld32(node + 8) == rec)
		return 1;
	node = find_node(rec);
	if (!node)
		return 0;
	*hint = node;
	return 1;
}

static inline __attribute__((always_inline)) int lookup_all(uint32_t n, const uint32_t *list)
{
	for (uint32_t i = 0; i < n; i++) {
		uint32_t h = list[i], lo = h & 0xffff, hi = h >> 16;
		if (lo) {
			if (lo > NTEX)
				return 0;
			if (!resident(rt_textab + (lo - 1) * 0x40, &hint_tex[lo - 1]))
				return 0;
		}
		if (hi) {
			if (hi > NCLUT)
				return 0;
			if (!resident(rt_clutab + (hi - 1) * 0x40, &hint_clut[hi - 1]))
				return 0;
		}
	}
	return 1;
}

static int tex_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t n = r->r[0];
	if (n - 1 >= MAX_N || !lookup_all(n, (const uint32_t *)(uintptr_t)r->r[1]))
		return SVC_RUN;
	r->r[0] = 0;
	return SVC_ANSWER;
}

#define P_PUSH8 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush.w\t{r8, r10, r11}\n"
SVC_HOOK_CODE(h_1b658, P_PUSH8);
svc_hook h_1b658 = {
	.addr = 0x1b658, .nreloc = 8, .name = "tex:reload", .before = tex_hook,
	.entry = h_1b658_entry, .tramp_fn = h_1b658_tramp, .nolock = 1,
};

static const struct {
	uint32_t at;
	const char *hex;
} tex_sigs[] = {
	{ 0x1b658, "f0b503af2de9000d92b01091" },
	{ 0x1b6d8, "130c0c9309ea9223234492b2" },
	{ 0x1b6ec, "03eb8212a2f1400b00225642" },
	{ 0x1b710, "0f9909680a4604e09368a342" },
	{ 0x1b718, "9368a34200f096805268002a" },
	{ 0x1b870, "78b188680af07cf8102109f0" },
	{ 0x1b89c, "f0b50246894603af002a5ed1" },
	{ 0x1bad8, "f0b503af2de9000d81b00090" },
	{ 0x1bc20, "f0b506468c4603af002e41d1" },
	{ 0x1ae5c, "b0b50146002002af00294ed0" },
	{ 0x1af08, "b0b50146002002af00294ed0" },
	{ 0x1b37c, "f0b503af4df8048dabb00446" },
	{ 0x1c200, "f0b54cf278110024c0f22701" },
	{ 0x1a7a4, "f0b503af2de9000d84b00091" },
};

void mvc2_tex_install(void)
{
	if (svc_switch_file("notexcache")) {
		tlog("tex: notexcache: game walk");
		return;
	}
	rt_textab = ld32(svc_rt(TEXTAB_SLOT));
	rt_clutab = ld32(svc_rt(CLUTAB_SLOT));
	rt_head = ld32(svc_rt(HEAD_SLOT));
	if (rt_textab != svc_rt(TEXTAB) || rt_clutab != svc_rt(CLUTAB) || rt_head != svc_rt(HEAD)) {
		tlog("tex: FUN_0001b658 tables mismatch (0x%x 0x%x 0x%x): game walk", (unsigned)TEXTAB,
		     (unsigned)CLUTAB, (unsigned)HEAD);
		return;
	}
	for (unsigned i = 0; i < sizeof(tex_sigs) / sizeof(tex_sigs[0]); i++)
		if (!svc_code_matches(tex_sigs[i].at, tex_sigs[i].hex)) {
			tlog("tex: 0x%x mismatch: game walk", (unsigned)tex_sigs[i].at);
			return;
		}
	if (svc_hook_install(&h_1b658) == 0)
		tlog("tex: FUN_0001b658 hints on");
}
