/* Physical button navigation for touch-only menus and hidden in-match touch glyphs. */
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cg/cg.h"     /* cg_png_ahead */
#include "fs/vfs.h"    /* IOS_BUNDLE */
#include "gl/gles.h"
#include "input.h"
#include "log.h"
#include "services.h"

/* ---- the hooks ------------------------------------------------------------------ */

/* The prologues the trampolines re-execute (none PC-relative). */
#define P_D89 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tvpush\t{d8, d9}\n"
#define P_R8 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tstr\tr8, [sp, #-4]!\n"
#define P_R8_10 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush\t{r8, r10}\n"
#define P_R8_11 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush\t{r8, r10, r11}\n"
#define P_45_D89 "\tpush\t{r4, r5, r7, lr}\n\tadd\tr7, sp, #8\n\tvpush\t{d8, d9}\n"
#define P_4_D89 "\tpush\t{r4, r7, lr}\n\tadd\tr7, sp, #4\n\tvpush\t{d8, d9}\n"

SVC_HOOK_CODE(h_2129fc, P_D89);
SVC_HOOK_CODE(h_212bc8, P_R8);
SVC_HOOK_CODE(h_212d6c, P_R8_11);
SVC_HOOK_CODE(h_212f9c, P_R8_11);
SVC_HOOK_CODE(h_2131a4, P_R8_10);
SVC_HOOK_CODE(h_2133d8, P_R8_11);
SVC_HOOK_CODE(h_213608, P_R8_10);
SVC_HOOK_CODE(h_2137c4, P_R8_10);
SVC_HOOK_CODE(h_213970, "\tpush\t{r4, r5, r7, lr}\n\tmovw\tr4, #0x1f8c\n\tadd\tr7, sp, #8\n");
SVC_HOOK_CODE(h_213b9c, P_R8_11);
SVC_HOOK_CODE(h_213ddc, P_D89);
SVC_HOOK_CODE(h_213eb4, P_D89);
SVC_HOOK_CODE(h_213f8c, P_D89);
SVC_HOOK_CODE(h_214064, P_D89);
SVC_HOOK_CODE(h_21413c, P_D89);
SVC_HOOK_CODE(h_214214, P_R8_11);
SVC_HOOK_CODE(h_214370, P_R8_11);
SVC_HOOK_CODE(h_214494, P_R8_11);
SVC_HOOK_CODE(h_2145fc, P_D89);
SVC_HOOK_CODE(h_2146d0, P_45_D89);
SVC_HOOK_CODE(h_2147bc, P_45_D89);
SVC_HOOK_CODE(h_21489c, P_45_D89);
SVC_HOOK_CODE(h_214970, P_D89);
SVC_HOOK_CODE(h_214a24, P_R8);
SVC_HOOK_CODE(h_214c8c, P_4_D89);
SVC_HOOK_CODE(h_214d98, P_D89);
SVC_HOOK_CODE(h_214e70, P_D89);
SVC_HOOK_CODE(h_214f48, P_D89);
SVC_HOOK_CODE(h_215020, P_D89);
SVC_HOOK_CODE(h_2150f8, P_D89);
SVC_HOOK_CODE(h_21270c, "\tmovw\tr1, #0x320e\n\tmovs\tr0, #0\n\tmovt\tr1, #12\n");

svc_hook h_2129fc, h_212bc8, h_212d6c, h_212f9c, h_2131a4, h_2133d8, h_213608, h_2137c4, h_213970, h_213b9c,
	h_213ddc, h_213eb4, h_213f8c, h_214064, h_21413c, h_214214, h_214370, h_214494, h_2145fc, h_2146d0,
	h_2147bc, h_21489c, h_214970, h_214a24, h_214c8c, h_214d98, h_214e70, h_214f48, h_215020, h_2150f8,
	h_21270c;

typedef struct {
	svc_hook *h;
	void (*entry)(void), (*tramp)(void);
	uint32_t addr, nreloc;
	const char *sig;             /* the first 12 bytes */
	volatile SceUInt64 at;       /* when it last ran (us); 0: never */
	volatile uint32_t args[4];
} screen_fn;

#define FN(var, a, n, s) { &var, var##_entry, var##_tramp, a, n, s, 0, { 0 } }

static screen_fn FNS[] = {
	FN(h_2129fc, 0x2129fc, 8, "f0b503af2ded048b064645f2"),
	FN(h_212bc8, 0x212bc8, 8, "f0b503af4df8048d2ded048b"),
	FN(h_212d6c, 0x212d6c, 8, "f0b503af2de9000d2ded048b"),
	FN(h_212f9c, 0x212f9c, 8, "f0b503af2de9000d2ded048b"),
	FN(h_2131a4, 0x2131a4, 8, "f0b503af2de900052ded048b"),
	FN(h_2133d8, 0x2133d8, 8, "f0b503af2de9000d2ded048b"),
	FN(h_213608, 0x213608, 8, "f0b503af2de900052ded048b"),
	FN(h_2137c4, 0x2137c4, 8, "f0b503af2de90005824642f2"),
	FN(h_213970, 0x213970, 8, "b0b541f68c7402afc0f20c04"),
	FN(h_213b9c, 0x213b9c, 8, "f0b503af2de9000d2ded048b"),
	FN(h_213ddc, 0x213ddc, 8, "f0b503af2ded048b064641f6"),
	FN(h_213eb4, 0x213eb4, 8, "f0b503af2ded048b064641f6"),
	FN(h_213f8c, 0x213f8c, 8, "f0b503af2ded048b064641f6"),
	FN(h_214064, 0x214064, 8, "f0b503af2ded048b064641f6"),
	FN(h_21413c, 0x21413c, 8, "f0b503af2ded048b064641f2"),
	FN(h_214214, 0x214214, 8, "f0b503af2de9000d2ded048b"),
	FN(h_214370, 0x214370, 8, "f0b503af2de9000d2ded048b"),
	FN(h_214494, 0x214494, 8, "f0b503af2de9000d2ded048b"),
	FN(h_2145fc, 0x2145fc, 8, "f0b503af2ded048b064641f2"),
	FN(h_2146d0, 0x2146d0, 8, "b0b502af2ded048b41f23e25"),
	FN(h_2147bc, 0x2147bc, 8, "b0b502af2ded048b044641f2"),
	FN(h_21489c, 0x21489c, 8, "b0b502af2ded048b054641f2"),
	FN(h_214970, 0x214970, 8, "f0b503af2ded048b40f69e75"),
	FN(h_214a24, 0x214a24, 8, "f0b503af4df8048d2ded048b"),
	FN(h_214c8c, 0x214c8c, 8, "90b501af2ded048b43f26640"),
	FN(h_214d98, 0x214d98, 8, "f0b503af2ded048b064640f6"),
	FN(h_214e70, 0x214e70, 8, "f0b503af2ded048b064640f6"),
	FN(h_214f48, 0x214f48, 8, "f0b503af2ded048b064640f6"),
	FN(h_215020, 0x215020, 8, "f0b503af2ded048b064640f6"),
	FN(h_2150f8, 0x2150f8, 8, "f0b503af2ded048b064640f2"),
	FN(h_21270c, 0x21270c, 10, "43f20e210020c0f20c017944"),
};
#define NFNS ((int)(sizeof(FNS) / sizeof(FNS[0])))

static int screen_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)user;
	for (int i = 0; i < NFNS; i++)
		if (FNS[i].h == h) {
			for (int k = 0; k < 4; k++)
				FNS[i].args[k] = regs->r[k];
			FNS[i].at = sceKernelGetProcessTimeWide();
			break;
		}
	return SVC_RUN;
}

/* ---- the screens up now ------------------------------------------------------- */

#define ACTIVE_US 150000   /* a screen whose function ran within this is up */

static int screenlog;

static screen_fn *fn_at(uint32_t addr)
{
	for (int i = 0; i < NFNS; i++)
		if (FNS[i].addr == addr)
			return &FNS[i];
	return NULL;
}

static int fn_up(const screen_fn *f, SceUInt64 now) { return f && f->at && now - f->at < ACTIVE_US; }

static void log_screens(void)
{
	static uint32_t last_mask;
	static uint32_t last_args[NFNS][2];
	SceUInt64 now = sceKernelGetProcessTimeWide();
	uint32_t mask = 0;
	int changed = 0;
	for (int i = 0; i < NFNS; i++)
		if (fn_up(&FNS[i], now)) {
			mask |= 1u << i;
			for (int k = 0; k < 2; k++)   /* the other words are often left over registers */
				if (FNS[i].args[k] != last_args[i][k])
					changed = 1;
		}
	if (mask == last_mask && !changed)
		return;
	char text[400];
	int n = snprintf(text, sizeof(text), "menu: screen 0x%x:",
	                 (unsigned)*(volatile int32_t *)(uintptr_t)svc_rt(0x2d590c));
	for (int i = 0; i < NFNS && n < (int)sizeof(text) - 48; i++)
		if (mask & (1u << i)) {
			n += snprintf(text + n, sizeof(text) - n, " %x(%d %d)", (unsigned)FNS[i].addr, (int)FNS[i].args[0],
			              (int)FNS[i].args[1]);
			for (int k = 0; k < 2; k++)
				last_args[i][k] = FNS[i].args[k];
		}
	last_mask = mask;
	tlog("%s", text);
}

static void log_scene(void)
{
	static int32_t last_scene = -99, last_sub = -99;
	int32_t scene = *(volatile int32_t *)(uintptr_t)svc_rt(0x3cf5fb8);
	int32_t sub = *(volatile int32_t *)(uintptr_t)svc_rt(0x3cf5fbc);
	if (scene != last_scene || sub != last_sub) {
		tlog("menu: iOS scene %d.%d", (int)scene, (int)sub);
		last_scene = scene;
		last_sub = sub;
	}
}

/* ---- the virtual finger -------------------------------------------------------
 *
 * A tap: the finger rests on (x, y) for TAP_FRAMES frames and lifts. A move
 * (to put the cursor on an item without choosing it): the finger presses the
 * item, slides to (x2, y2), where there is no item, and lifts there. The PS2
 * code reads a press's position when it starts and a release's where it
 * ends (FUN_00212808); a slide in between changes nothing. */
#define TAP_FRAMES 6
#define PRESS_FRAMES 4
#define SLIDE_FRAMES 3
#define GAP_FRAMES 2      /* finger up between two gestures */
#define FINGER_ID 0x6d76
#define TOUCH0_STATE 0x2d593c   /* the first finger's state (FUN_002126dc): 0 none, 1 down, 2 up */

static struct {
	int frames;           /* frames left with the finger down */
	int slide_at;         /* frames left when it moves to (x2, y2); 0: a tap */
	int gap;              /* frames to wait before the next gesture */
	int clear;            /* a move: the finger's state cleared once its release was seen */
	float x, y, x2, y2;   /* picture points (480x320) */
} finger;

static int finger_busy(void) { return finger.frames > 0 || finger.gap > 0; }

static void finger_tap(float x, float y)
{
	finger.frames = TAP_FRAMES;
	finger.slide_at = 0;
	finger.clear = 0;
	finger.x = x;
	finger.y = y;
}

static void finger_move(float x, float y, float x2, float y2)
{
	finger.frames = PRESS_FRAMES + SLIDE_FRAMES;
	finger.slide_at = SLIDE_FRAMES;
	finger.clear = 1;
	finger.x = x;
	finger.y = y;
	finger.x2 = x2;
	finger.y2 = y2;
}

static void finger_frame(input_state *in)
{
	if (finger.frames <= 0) {
		if (finger.gap > 0 && --finger.gap == 0 && finger.clear) {
			/* A move lifts the finger where there is no item, and the
			 * screens then light the item under the finger (none) instead
			 * of the cursor's, as the Secret Factor menu showed (a tester,
			 * 2026-11-05): with the release seen, no finger at all, as
			 * before the first touch. */
			volatile uint32_t *st = (volatile uint32_t *)(uintptr_t)svc_rt(TOUCH0_STATE);
			if (*st == 2)
				*st = 0;
			finger.clear = 0;
		}
		return;
	}
	int slid = finger.slide_at && finger.frames <= finger.slide_at;
	float x = slid ? finger.x2 : finger.x, y = slid ? finger.y2 : finger.y;
	if (--finger.frames == 0)
		finger.gap = GAP_FRAMES;
	if (in->ntouch >= MAX_TOUCH)
		return;
	float r[4];
	gles_picture_rect(r);
	touch_point *p = &in->touch[in->ntouch++];
	p->id = FINGER_ID;
	p->x = r[0] + x * (r[2] / 480.0f);
	p->y = r[1] + y * (r[3] / 320.0f);
}

/* ---- the list screens ---------------------------------------------------------
 *
 * Their function is int f(int cursor) and tests the rectangles of a table in
 * the image ({x0, y0, x1, y1}, ints, 480x320 points; an all-zero one is an
 * item not shown). The d-pad moves to the nearest item in its direction
 * (the mode select moves its cursor with the d-pad itself), X taps the
 * cursor's item, circle and select tap the screen's EXIT item when it has
 * one, and on the rows whose value a tap changes left and right tap too.
 * Where the PS2 code takes the d-pad and X itself (the shop), only back is
 * done here. */
typedef struct {
	uint32_t fn, table;
	int8_t n, back;            /* rectangles; back's index, -1: none */
	uint16_t values;           /* rows whose value a tap changes: left and right tap them */
	uint8_t pad_moves;         /* the PS2 code moves the cursor with the d-pad itself */
	uint8_t back_only;         /* the PS2 code takes the d-pad and X itself: only back here */
	const char *what;
} list_screen;

static const list_screen LISTS[] = {
	{ 0x2150f8, 0x2813dc, 9, -1, 0, 1, 0, "mode select (screen 2)" },
	{ 0x214d98, 0x28126c, 9, 8, 0x7f, 0, 0, "game option (screen 3)" },   /* FUN_0002ce90: rows 0-6 cycle */
	{ 0x215020, 0x28137c, 6, 5, 0, 0, 0, "option mode (screen 4)" },
	{ 0x214f48, 0x28133c, 4, 3, 0, 0, 0, "score ranking (screen 5)" },
	{ 0x214e70, 0x2812fc, 4, 3, 0, 0, 0, "secret factor (screen 6)" },
	{ 0x21413c, 0x2810bc, 5, 4, 0, 0, 1, "training pause submenu (screen 0x12)" },
	{ 0x214064, 0x28107c, 4, 3, 0, 0, 1, "training pause submenu (screen 0x13)" },
	{ 0x213eb4, 0x280f9c, 8, 7, 0, 0, 1, "training option (screen 0x14)" },
	{ 0x213ddc, 0x280f7c, 2, -1, 0, 0, 1, "training pause submenu (screen 0x15)" },
	{ 0x213f8c, 0x28101c, 6, 5, 0, 0, 1, "training pause submenu (screen 0x16)" },
	{ 0x214970, 0x2811cc, 2, 1, 0, 0, 0, "the shop's Yes / No (FUN_00214970)" },
	{ 0x214a24, 0x28123c, 1, 0, 0, 0, 1, "the shop's EXIT (screen 0x1e)" },
	{ 0x2145fc, 0x28110c, 1, 0, 0, 0, 1, "your characters' EXIT (screen 7)" },
};
#define NLISTS ((int)(sizeof(LISTS) / sizeof(LISTS[0])))

typedef struct { int x0, y0, x1, y1; } rect;

static rect item(const list_screen *l, int i)
{
	const int32_t *t = (const int32_t *)(uintptr_t)svc_rt(l->table + 16u * (unsigned)i);
	rect r = { t[0], t[1], t[2], t[3] };
	return r;
}

static int shown(rect r) { return r.x1 > r.x0 && r.y1 > r.y0; }

static int inside_any(const list_screen *l, float x, float y)
{
	for (int i = 0; i < l->n; i++) {
		rect r = item(l, i);
		if (shown(r) && x >= r.x0 - 8 && x <= r.x1 + 8 && y >= r.y0 - 8 && y <= r.y1 + 8)
			return 1;
	}
	return 0;
}

/* A point of the picture with no item of the screen (the finger lifts there). */
static void empty_point(const list_screen *l, float *x, float *y)
{
	static const float CAND[][2] = { { 4, 160 }, { 4, 300 }, { 4, 40 }, { 240, 316 }, { 240, 4 }, { 476, 160 } };
	for (unsigned i = 0; i < sizeof(CAND) / sizeof(CAND[0]); i++)
		if (!inside_any(l, CAND[i][0], CAND[i][1])) {
			*x = CAND[i][0];
			*y = CAND[i][1];
			return;
		}
	*x = CAND[0][0];
	*y = CAND[0][1];
}

/* The nearest shown item from `from` in direction (dx, dy) (one of them 0);
 * none that way: the farthest the other way (the list wraps). */
static int neighbour(const list_screen *l, int from, int dx, int dy)
{
	rect c = item(l, from);
	float cx = (c.x0 + c.x1) / 2.0f, cy = (c.y0 + c.y1) / 2.0f;
	int best = -1, wrap = -1;
	float best_score = 1e9f, wrap_score = 1e9f;
	for (int i = 0; i < l->n; i++) {
		rect r = item(l, i);
		if (i == from || !shown(r))
			continue;
		float ix = (r.x0 + r.x1) / 2.0f - cx, iy = (r.y0 + r.y1) / 2.0f - cy;
		float along = dx ? ix * dx : iy * dy, across = dx ? iy : ix;
		if (across < 0)
			across = -across;
		float score = along + 2 * across;
		if (along > 4) {
			if (score < best_score) {
				best_score = score;
				best = i;
			}
		} else if (score < wrap_score) {   /* the farthest back, near the line */
			wrap_score = score;
			wrap = i;
		}
	}
	return best >= 0 ? best : wrap;
}

static void list_input(const list_screen *l, const screen_fn *f, const input_state *in)
{
	int cursor = (int)f->args[0];
	if (cursor < 0 || cursor >= l->n || !shown(item(l, cursor))) {
		cursor = -1;   /* none yet: the first shown item */
		for (int i = 0; i < l->n && cursor < 0; i++)
			if (shown(item(l, i)))
				cursor = i;
		if (cursor < 0)
			return;
	}
	if ((in->pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)) && l->back >= 0 && shown(item(l, l->back))) {
		rect r = item(l, l->back);
		finger_tap((r.x0 + r.x1) / 2.0f, (r.y0 + r.y1) / 2.0f);
		return;
	}
	if (l->back_only)
		return;
	if (in->pressed & SCE_CTRL_CROSS) {
		rect r = item(l, cursor);
		finger_tap((r.x0 + r.x1) / 2.0f, (r.y0 + r.y1) / 2.0f);
		return;
	}
	if ((l->values >> cursor & 1) && (input_repeat(in, SCE_CTRL_LEFT) || input_repeat(in, SCE_CTRL_RIGHT))) {
		rect r = item(l, cursor);   /* the next value */
		finger_tap((r.x0 + r.x1) / 2.0f, (r.y0 + r.y1) / 2.0f);
		return;
	}
	if (l->pad_moves)
		return;
	int dx = 0, dy = 0;
	if (input_repeat(in, SCE_CTRL_UP))
		dy = -1;
	else if (input_repeat(in, SCE_CTRL_DOWN))
		dy = 1;
	else if (input_repeat(in, SCE_CTRL_LEFT))
		dx = -1;
	else if (input_repeat(in, SCE_CTRL_RIGHT))
		dx = 1;
	if (!dx && !dy)
		return;
	int to = neighbour(l, cursor, dx, dy);
	if (to < 0)
		return;
	rect r = item(l, to);
	float ex, ey;
	empty_point(l, &ex, &ey);
	finger_move((r.x0 + r.x1) / 2.0f, (r.y0 + r.y1) / 2.0f, ex, ey);
}

/* YOUR CHARACTERS (screen 7, FUN_0003c988 and FUN_0003c634) reads no
 * direction (triangle leaves). Its grid is 8x8 cells of 28x26 points from
 * (17, 90) (FUN_002147bc; YC_GRID: a cell's character id, -1 none): a press
 * on a character owned shows it. The character shown is the characters'
 * panel's +5, a place in YC_ORDER; FUN_0003d0fc(panel, set) tests the grid
 * for it, and for the stages' panel too (set 0, with a cell of its own), so
 * FUN_002147bc's argument is not always the cursor's cell: a hook keeps the
 * panel of the calls with set. The stages' list (FUN_0021489c, its argument
 * the stage shown, 7 while EXIT is lit) shows a stage on a press. The d-pad
 * taps the nearest owned character that way (along the row, or in the next
 * row that has one, the nearest column), L and R the previous or the next
 * stage; circle and select tap EXIT (LISTS). */
#define YC_GRID_TEST 0x2147bc
#define YC_STAGE_TEST 0x21489c
#define YC_GRID 0x25eda4       /* signed char [64] */
#define YC_ORDER 0x25ed6c      /* the 56 characters' ids in CHR No. order */
#define YC_STAGES 0x28115c     /* the 7 stages' rectangles */
#define YC_GAME 0x298480       /* -> -> G: the characters owned, a bit an id at +0x30 (ids 0-31) and +0x34 */

SVC_HOOK_CODE(h_3d0fc, P_R8);
svc_hook h_3d0fc;
static volatile uint32_t yc_panel;   /* the characters' panel, 0: not known */

static int yc_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)h;
	(void)user;
	if (regs->r[1])
		yc_panel = regs->r[0];
	return SVC_RUN;
}

/* the cell of the character shown, or -1 */
static int yc_cursor(const int8_t *grid)
{
	uint32_t panel = yc_panel;
	if (!panel)
		return -1;
	unsigned k = *(volatile uint8_t *)(uintptr_t)(panel + 5);
	if (k >= 56)
		return -1;
	int id = ((const uint8_t *)(uintptr_t)svc_rt(YC_ORDER))[k];
	for (int c = 0; c < 64; c++)
		if (grid[c] == id)
			return c;
	return -1;
}

static int yc_owned(const int8_t *grid, uint32_t g, int cell)
{
	int id = grid[cell];
	if (id < 0)
		return 0;
	if (!g)
		return 1;
	return *(volatile uint32_t *)(uintptr_t)(g + (id < 32 ? 0x30u : 0x34u)) >> (id & 31) & 1;
}

static int yc_step(const int8_t *grid, uint32_t g, int from, int dx, int dy)
{
	int r = from / 8, c = from % 8;
	for (int k = 1; k < 8; k++) {
		if (dx) {   /* along the row, round */
			int cc = (c + dx * k + 8) % 8;
			if (yc_owned(grid, g, r * 8 + cc))
				return r * 8 + cc;
			continue;
		}
		int rr = (r + dy * k + 8) % 8, best = -1;   /* the next row with one, round */
		for (int cc = 0; cc < 8; cc++)
			if (yc_owned(grid, g, rr * 8 + cc) && (best < 0 || abs(cc - c) < abs(best - c)))
				best = cc;
		if (best >= 0)
			return rr * 8 + best;
	}
	return -1;
}

/* 1 when the buttons did something on YOUR CHARACTERS */
static int yc_input(const input_state *in, SceUInt64 now)
{
	const screen_fn *f = fn_at(YC_GRID_TEST);
	if (!fn_up(f, now))
		return 0;
	int dx = 0, dy = 0;
	if (input_repeat(in, SCE_CTRL_UP))
		dy = -1;
	else if (input_repeat(in, SCE_CTRL_DOWN))
		dy = 1;
	else if (input_repeat(in, SCE_CTRL_LEFT))
		dx = -1;
	else if (input_repeat(in, SCE_CTRL_RIGHT))
		dx = 1;
	if (dx || dy) {
		const int8_t *grid = (const int8_t *)(uintptr_t)svc_rt(YC_GRID);
		uint32_t gp = *(volatile uint32_t *)(uintptr_t)svc_rt(YC_GAME);
		uint32_t g = gp ? *(volatile uint32_t *)(uintptr_t)gp : 0;
		int from = yc_cursor(grid);
		if (from < 0)
			from = f->args[0] < 64 ? (int)f->args[0] : 0;
		int to = yc_step(grid, g, from, dx, dy);
		if (to >= 0 && to != from)
			finger_tap(17 + (to % 8) * 28 + 14, 90 + (to / 8) * 26 + 13);
		return 1;
	}
	int ds = 0;
	if (input_repeat(in, SCE_CTRL_RTRIGGER) || input_repeat(in, SCE_CTRL_R1))
		ds = 1;
	else if (input_repeat(in, SCE_CTRL_LTRIGGER) || input_repeat(in, SCE_CTRL_L1))
		ds = -1;
	const screen_fn *s = fn_at(YC_STAGE_TEST);
	if (!ds || !fn_up(s, now))   /* no stages' list without a stage */
		return 0;
	int cur = (int)s->args[0];
	int to = cur >= 0 && cur < 7 ? (cur + ds + 7) % 7 : 0;
	const int32_t *t = (const int32_t *)(uintptr_t)svc_rt(YC_STAGES + 16u * (unsigned)to);
	finger_tap((t[0] + t[2]) / 2.0f, (t[1] + t[3]) / 2.0f);
	return 1;
}

/* ---- the iOS dialogs (FUN_00224468) -------------------------------------------
 *
 * The iOS part of the app uses one shared dialog widget (FUN_00224468, state
 * at IOS_DLG) for "Continue?" YES/NO (scene 14), VS MODE notices, DISPLAY and
 * ~30 other prompts. Each item i (0..n-1, 0x118 bytes from +0xae0) has an
 * enabled flag at +0x00, a close-vs-cycle flag at +0x0c and its button widget
 * at +0x28 (hit-tested by FUN_00222d18 against TOUCH0, swapping x/y when
 * IOS_ORIENT >= 2). A tap on an unfocused item calls FUN_00223cac to move the
 * highlight there with its sound; a tap on the focused item (+0x15d4) confirms
 * it (or cycles its option when +0x0c is 0). */
#define IOS_DLG 0x36afa58
#define IOS_ORIENT 0x36b1d9c   /* FUN_00226368: < 2 portrait, >= 2 landscape */
#define IOS_DLG_ITEMS 16
#define BACK_X 456.0f          /* the round back button, picture points */
#define BACK_Y 22.0f

SVC_HOOK_CODE(h_224468, P_R8_10);
svc_hook h_224468;
static volatile SceUInt64 ios_dlg_at;

static int ios_dlg_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)h;
	(void)regs;
	(void)user;
	ios_dlg_at = sceKernelGetProcessTimeWide();
	return SVC_RUN;
}

static int ios_dlg_up(SceUInt64 now)
{
	if (!ios_dlg_at || now - ios_dlg_at >= ACTIVE_US)
		return 0;
	uintptr_t sl = (uintptr_t)svc_rt(IOS_DLG);
	return *(volatile int32_t *)(sl + 0x04) != 0;
}

static int dlg_btn_center(uintptr_t btn, float *cx, float *cy)
{
	if (!btn)
		return 0;
	if (!*(volatile int32_t *)(btn + 0xc4) || !*(volatile int32_t *)(btn + 0xc8)
	    || !*(volatile int32_t *)(btn + 0xd0))
		return 0;
	const volatile float *f = (const volatile float *)btn;
	float w = f[6], h = f[7];
	if (w == 0.0f || h == 0.0f)
		return 0;
	int portrait = *(volatile uint32_t *)(uintptr_t)svc_rt(IOS_ORIENT) < 2;
	float x = portrait ? f[0] : f[1];
	float y = portrait ? f[1] : f[0];
	float bw = portrait ? w : h;
	float bh = portrait ? h : w;
	*cx = x + bw * 0.5f;
	*cy = y + bh * 0.5f;
	return 1;
}

static int dlg_item_center(uintptr_t sl, int i, float *cx, float *cy)
{
	uintptr_t base = sl + 0xae0u + 0x118u * (unsigned)i;
	if (!*(volatile int32_t *)base)
		return 0;
	return dlg_btn_center(base + 0x28u, cx, cy);
}

static void ios_dlg_input(const input_state *in)
{
	uintptr_t sl = (uintptr_t)svc_rt(IOS_DLG);
	if (*(volatile int32_t *)(sl + 0x60) != 0 || *(volatile int32_t *)(sl + 0x30) == 0)
		return;   /* fading in or closing */
	int n = *(volatile int32_t *)(sl + 0x15d0);
	int cur = *(volatile int32_t *)(sl + 0x15d4);
	int top = *(volatile int32_t *)(sl + 0x15e8);
	int has_back = *(volatile int32_t *)(sl + 0x20) != 0;
	int has_pair = *(volatile int32_t *)(sl + 0x24) != 0;
	if (n < 0)
		n = 0;
	if (n > IOS_DLG_ITEMS)
		n = IOS_DLG_ITEMS;
	if (top < 0 || top >= n)
		top = 0;
	int vis_end = top + 5 < n ? top + 5 : n;
	float cx, cy;

	if (in->pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)) {
		if (has_back) {
			finger_tap(BACK_X, BACK_Y);
			return;
		}
		if (has_pair && dlg_btn_center(sl + 0x548u, &cx, &cy)) {
			finger_tap(cx, cy);
			return;
		}
		if (n > 0) {
			for (int i = vis_end - 1; i >= top; i--)
				if (dlg_item_center(sl, i, &cx, &cy)) {
					finger_tap(cx, cy);
					return;
				}
		} else if (has_pair && dlg_btn_center(sl + 0x45cu, &cx, &cy)) {
			finger_tap(cx, cy);
			return;
		}
		return;
	}

	if (in->pressed & (SCE_CTRL_CROSS | SCE_CTRL_START)) {
		if (n > 0) {
			if (cur >= top && cur < vis_end && dlg_item_center(sl, cur, &cx, &cy)) {
				finger_tap(cx, cy);
				return;
			}
			for (int i = top; i < vis_end; i++)
				if (dlg_item_center(sl, i, &cx, &cy)) {
					finger_tap(cx, cy);
					return;
				}
		}
		if (has_pair && dlg_btn_center(sl + 0x45cu, &cx, &cy))
			finger_tap(cx, cy);
		return;
	}

	if (n > 1) {
		int lr = input_repeat(in, SCE_CTRL_LEFT) ? -1 : input_repeat(in, SCE_CTRL_RIGHT) ? 1 : 0;
		if (lr && cur >= top && cur < vis_end) {
			uintptr_t base = sl + 0xae0u + 0x118u * (unsigned)cur;
			if (*(volatile int32_t *)(base + 0x0c) == 0 && dlg_item_center(sl, cur, &cx, &cy)) {
				finger_tap(cx, cy);   /* option-cycling row */
				return;
			}
		}
		int dir = input_repeat(in, SCE_CTRL_UP) ? -1 : input_repeat(in, SCE_CTRL_DOWN) ? 1 : 0;
		if (!dir && n == 2)
			dir = lr;
		if (dir) {
			int span = vis_end - top;
			int from = (cur >= top && cur < vis_end) ? cur : top;
			for (int k = 1; k < span; k++) {
				int to = top + (from - top + dir * k + span) % span;
				if (dlg_item_center(sl, to, &cx, &cy)) {
					finger_tap(cx, cy);
					return;
				}
			}
		}
	}
}

/* ---- the iOS screens ----------------------------------------------------------
 *
 * The iOS part of the app has screens of its own over the PS2 game: a state
 * machine (FUN_0022d048) whose state is IOS_SCENE, 13 while the PS2 game has
 * the screen. They have the round back button at the top right. */
#define IOS_SCENE 0x3cf5fb8
enum { SCENE_HELP = 9, SCENE_BTVS = 11, SCENE_PS2 = 13, SCENE_CMDLIST = 28, SCENE_CREDITS = 32, SCENE_DISPLAY = 35 };

static int display_row;        /* the DISPLAY window's row the buttons are on */

static void cl_slide(const input_state *in);   /* the Command List (below) */

static void ios_input(int scene, const input_state *in)
{
	if (in->pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)) {
		finger_tap(BACK_X, BACK_Y);
		return;
	}
	if (scene == SCENE_BTVS) {         /* VS MODE's notice (FUN_00230be8): its OK opens the online lobby */
		if (in->pressed & (SCE_CTRL_CROSS | SCE_CTRL_START))
			finger_tap(240, 239);
	} else if (scene == SCENE_HELP) {  /* the pages' arrows */
		if (input_repeat(in, SCE_CTRL_LEFT))
			finger_tap(17, 159);
		else if (input_repeat(in, SCE_CTRL_RIGHT))
			finger_tap(462, 159);
	} else if (scene == SCENE_DISPLAY) {   /* SCREEN SIZE and SCREEN ORIENTATION: a tap changes them */
		static const float ROW_Y[2] = { 111, 147 };
		if (input_repeat(in, SCE_CTRL_UP) || input_repeat(in, SCE_CTRL_DOWN)) {
			display_row ^= 1;
			finger_move(240, ROW_Y[display_row], 4, 300);
		} else if (in->pressed & SCE_CTRL_CROSS)
			finger_tap(240, ROW_Y[display_row]);
	} else if (scene == SCENE_CMDLIST)
		cl_slide(in);
}

/* ---- the Command List (iOS scene 28) ---------------------------------------------
 *
 * The pause menus open it (FUN_001fdf08, and FUN_001fe23c in training, give
 * it the team's characters: FUN_00242b08) and FUN_002434dc runs it (state 1
 * of FUN_00242d68's table, CL_STATE). A finger's drag scrolls the list by 1.5
 * times its move, and the last move goes on by itself, divided by 1.4 a frame
 * (CL_GLIDE; CL_GLIDE_UP says which way); a sideways slide of more than 8
 * points (FUN_002423d0) shows the team's next character (to the right) or
 * the previous one. Here up and down (and the right stick) set that glide,
 * about a row for a press and on while held; left, right, L and R slide the
 * virtual finger sideways; circle and select tap the back button (ios_input).
 *
 * It shows once its eleven 512x512 images are loaded (cl_bg, cl_window, and
 * each character's picture, moves and move names: FUN_00242d94), all in one
 * frame of the GL thread (FUN_0022c8d0), which on a slow memory card took
 * about a second. As soon as a pause menu is up they are read and decoded
 * ahead (cg_png_ahead), and they are dropped when the PS2 game goes on
 * without the list. */
#define CL_STATE 0xb5440b0       /* 1: the list is up; the next word, its step: 1 once faded in */
#define CL_GLIDE 0xb545c78       /* float: points a frame */
#define CL_GLIDE_UP 0xb545c88    /* 1: the glide shows what is above (as a finger going down) */
#define CL_PRESS_GLIDE 14.0f     /* about a row (47 points) with the slowing */
#define CL_HOLD_GLIDE 6.0f
#define CL_HOLD_US 200000        /* held this long: the glide goes on */
#define CL_SLIDE_X 240.0f        /* the sideways slide, picture points */
#define CL_SLIDE_Y 160.0f
#define CL_SLIDE 60.0f
#define CL_TEAM 0x2984f0         /* -> the PS2 game's characters: an id at +1 + 0xb70 k (FUN_001fdf08) */
#define CL_TEX_NAMES 0x2d24bc    /* the iOS textures' file names, the iPhone's (FUN_0022c8d0) */
#define CL_TEX_FRAME 0x295a60    /* cl_bg's and cl_window's texture numbers */
#define CL_TEX_CHAR 0x295a98     /* a character's three (picture, moves, move names): 3 words an id */
#define CL_TEX_COUNT 0x22d
#define CL_CHARS 59              /* ids 0-0x3a (FUN_002423d0) */
#define CL_DROP_US 1000000       /* the PS2 game this long without a pause menu: the images dropped */

static int cl_up(void)
{
	volatile int32_t *st = (volatile int32_t *)(uintptr_t)svc_rt(CL_STATE);
	return st[0] == 1 && st[1] == 1;
}

static void cl_slide(const input_state *in)
{
	int dx = 0;
	if (input_repeat(in, SCE_CTRL_RIGHT) || input_repeat(in, SCE_CTRL_RTRIGGER) || input_repeat(in, SCE_CTRL_R1))
		dx = 1;
	else if (input_repeat(in, SCE_CTRL_LEFT) || input_repeat(in, SCE_CTRL_LTRIGGER) || input_repeat(in, SCE_CTRL_L1))
		dx = -1;
	if (dx && cl_up())
		finger_move(CL_SLIDE_X, CL_SLIDE_Y, CL_SLIDE_X + dx * CL_SLIDE, CL_SLIDE_Y);
}

static void cl_scroll(const input_state *in)
{
	static SceUInt64 since;   /* when up or down was pressed; 0: neither held */
	int dir = (in->held & SCE_CTRL_UP) ? -1 : (in->held & SCE_CTRL_DOWN) ? 1 : 0;   /* 1: further down the list */
	float v;
	if (!cl_up()) {
		since = 0;
		return;
	}
	if (dir) {
		SceUInt64 now = sceKernelGetProcessTimeWide();
		if (!since) {
			since = now;
			v = CL_PRESS_GLIDE;
		} else if (now - since >= CL_HOLD_US)
			v = CL_HOLD_GLIDE;
		else
			return;
	} else {
		since = 0;
		int ry = (int)in->ry - 128;   /* the right stick: faster the further it goes */
		if (ry > -32 && ry < 32)
			return;
		dir = ry > 0 ? 1 : -1;
		v = (float)((ry > 0 ? ry : -ry) - 32) * (10.0f / 96);
	}
	*(volatile float *)(uintptr_t)svc_rt(CL_GLIDE) = dir > 0 ? -v : v;   /* further down: the list goes up */
	*(volatile int32_t *)(uintptr_t)svc_rt(CL_GLIDE_UP) = dir < 0;
}

static uint32_t rd32(uint32_t link) { return *(volatile uint32_t *)(uintptr_t)svc_rt(link); }

/* the team's images, in the order FUN_0022c8d0 loads them (by texture number) */
static void cl_queue(void)
{
	uint32_t team = rd32(CL_TEAM);
	if (!team)
		return;
	int ids[3];
	uint32_t tex[11];
	int n = 0;
	tex[n++] = rd32(CL_TEX_FRAME);
	tex[n++] = rd32(CL_TEX_FRAME + 4);
	for (int k = 0; k < 3; k++) {
		ids[k] = *(volatile uint8_t *)(uintptr_t)(team + 1 + 0xb70u * (unsigned)k);
		for (int j = 0; j < 3 && ids[k] < CL_CHARS; j++)
			tex[n++] = rd32(CL_TEX_CHAR + 4u * (unsigned)(ids[k] * 3 + j));
	}
	for (int i = 1; i < n; i++)
		for (int j = i; j > 0 && tex[j - 1] > tex[j]; j--) {
			uint32_t t = tex[j];
			tex[j] = tex[j - 1];
			tex[j - 1] = t;
		}
	char *paths[11];
	int np = 0;
	for (int i = 0; i < n; i++) {
		uint32_t name = tex[i] < CL_TEX_COUNT ? rd32(CL_TEX_NAMES + 4 * tex[i]) : 0;
		if (!name)
			continue;
		size_t len = sizeof(IOS_BUNDLE) + 1 + strlen((const char *)(uintptr_t)name);
		if ((paths[np] = malloc(len)) != NULL)
			snprintf(paths[np++], len, "%s/%s", IOS_BUNDLE, (const char *)(uintptr_t)name);
	}
	cg_png_ahead((const char *const *)paths, np);
	for (int i = 0; i < np; i++)
		free(paths[i]);
	tlog("menu: cmdlist prefetch %d images, chars %d %d %d", np, ids[0], ids[1], ids[2]);
}

static void cl_ahead(int scene, SceUInt64 now)
{
	static int was_menu, last_scene, queued;
	static SceUInt64 menu_at;   /* when a pause menu was last up */
	const int menu = fn_up(fn_at(0x214214), now) || fn_up(fn_at(0x214494), now);   /* their touch tests */
	const int left_list = last_scene == SCENE_CMDLIST && scene != SCENE_CMDLIST;   /* it dropped them */
	if (menu && (!was_menu || left_list)) {
		cl_queue();
		queued = 1;
	}
	if (menu)
		menu_at = now;
	else if (queued && scene == SCENE_PS2 && now - menu_at > CL_DROP_US) {
		cg_png_ahead_drop();
		queued = 0;
	}
	was_menu = menu;
	last_scene = scene;
}

/* ---- the shop (screen 0x1e, FUN_00214a24) --------------------------------------
 *
 * The shop's update (0x2ea38) reads Cross and Triangle from the PS2 pad, but
 * does not read the d-pad at all: scrolling and card selection only happen
 * through FUN_00214a24's three touch tables (0x2811ec: left/right arrows;
 * 0x28120c: the 3 visible cards; 0x28123c: EXIT). Left/right move across the
 * 3 visible cards and tap the carousel arrows at the edges; L/R scroll the
 * carousel directly. Circle/Select still tap EXIT via LISTS. */
#define SHOP_TEST 0x214a24
#define SHOP_YESNO 0x214970

static int shop_input(const input_state *in, SceUInt64 now)
{
	const screen_fn *f = fn_at(SHOP_TEST);
	if (!fn_up(f, now) || fn_up(fn_at(SHOP_YESNO), now))
		return 0;
	static const float CARD_X[3] = { 100.0f, 240.0f, 380.0f };
	int cur = (int)f->args[0];
	if (input_repeat(in, SCE_CTRL_LTRIGGER) || input_repeat(in, SCE_CTRL_L1)) {
		finger_tap(27.0f, 145.0f);
		return 1;
	}
	if (input_repeat(in, SCE_CTRL_RTRIGGER) || input_repeat(in, SCE_CTRL_R1)) {
		finger_tap(452.5f, 145.0f);
		return 1;
	}
	if (input_repeat(in, SCE_CTRL_LEFT)) {
		if (cur == 1)
			finger_move(CARD_X[0], 143.5f, 4.0f, 40.0f);
		else if (cur == 2)
			finger_move(CARD_X[1], 143.5f, 4.0f, 40.0f);
		else if (cur == 0)
			finger_tap(27.0f, 145.0f);
		else
			finger_move(CARD_X[0], 143.5f, 4.0f, 40.0f);
		return 1;
	}
	if (input_repeat(in, SCE_CTRL_RIGHT)) {
		if (cur == 0)
			finger_move(CARD_X[1], 143.5f, 4.0f, 40.0f);
		else if (cur == 1)
			finger_move(CARD_X[2], 143.5f, 4.0f, 40.0f);
		else if (cur == 2)
			finger_tap(452.5f, 145.0f);
		else
			finger_move(CARD_X[2], 143.5f, 4.0f, 40.0f);
		return 1;
	}
	return 0;
}

/* 1 while a match pause menu or training pause submenu is up (for mvc2_input.c
 * to pace d-pad pulses instead of triggering the PS2 engine's rapid repeat). */
int mvc2_in_pause_menu(void)
{
	static const uint32_t PAUSE_FNS[] = {
		0x214214, 0x214494, 0x21413c, 0x214064, 0x213eb4, 0x213ddc, 0x213f8c,
	};
	SceUInt64 now = sceKernelGetProcessTimeWide();
	for (unsigned i = 0; i < sizeof(PAUSE_FNS) / sizeof(PAUSE_FNS[0]); i++)
		if (fn_up(fn_at(PAUSE_FNS[i]), now))
			return 1;
	return 0;
}

/* ---- the rankings ------------------------------------------------------------------
 *
 * SCORE RANKING's three pages (screen 0x19, FUN_0002f61c) scroll their rows
 * with the marks above and below them (FUN_00214c8c's two rectangles, a
 * press), and the back button leaves. Up and left tap the upper mark, down
 * and right the lower one, circle and select the back button. */
#define RANK_TEST 0x214c8c
#define RANK_MARKS 0x28124c

static void rank_input(const input_state *in)
{
	int mark = -1;
	if (in->pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)) {
		finger_tap(BACK_X, BACK_Y);
		return;
	}
	if (input_repeat(in, SCE_CTRL_UP) || input_repeat(in, SCE_CTRL_LEFT))
		mark = 0;
	else if (input_repeat(in, SCE_CTRL_DOWN) || input_repeat(in, SCE_CTRL_RIGHT))
		mark = 1;
	if (mark < 0)
		return;
	const int32_t *t = (const int32_t *)(uintptr_t)svc_rt(RANK_MARKS + 16u * (unsigned)mark);
	finger_tap((t[0] + t[2]) / 2.0f, (t[1] + t[3]) / 2.0f);
}

/* ---- matches: no touch controls drawn ------------------------------------------
 *
 * FUN_0021aaac draws the touch stick (with an alpha of its own, 0x2d60c4).
 * The rest are sprites FUN_00216954 adds (texture, sprite, x, y in 480x320
 * points) from the touch controls' code at 0x2186a4-0x21ae38: FUN_002186a4
 * the pressed buttons' highlights, FUN_00219d30 the buttons and the arrows
 * around assist and SP, FUN_00219ab0 the stick's knob. Their places are the
 * round buttons' table at 0x2d59d0 (36-byte entries: x, y floats; 2 punch,
 * 3 kick, 4 assist, 6 SP, 33 the pause button). The Vita's buttons do all
 * of it (mvc2_input.c; Start pauses), so in a match a hook skips
 * FUN_0021aaac and a hook on FUN_00216954 drops what the others add: the
 * stick, punch, kick, assist, SP and the PAUSE label at the top are not drawn
 * (they still work by touch), nor the order screen's buttons before a fight
 * (below). Controlled by the "showpad" setting in DATA_DIR / setup menu. */
#define PS2_RUNNING 0x2d69bc   /* 1 while the PS2 game runs */
#define PS2_SCREEN 0x2d590c    /* current PS2 screen id; 0/1: gameplay, loading, transitions */
#define PAD_EDITOR 0x36b1ca4   /* FUN_00226138()+4: non-zero in iOS BUTTON CONFIG layout editor */
#define IN_MATCH 0x36b2004     /* 1 in a match (mvc2.c: SKIP_FIXED) */

static volatile int pad_all;   /* every touch control drawn */

static int in_match(void)
{
	return *(volatile int32_t *)(uintptr_t)svc_rt(PS2_RUNNING) == 1
	    && *(volatile int32_t *)(uintptr_t)svc_rt(IN_MATCH) != 0;
}

static int pad_editor(void)
{
	return *(volatile int32_t *)(uintptr_t)svc_rt(PAD_EDITOR) != 0;
}

SVC_HOOK_CODE(h_216954, P_R8_11);
SVC_HOOK_CODE(h_21aaac, P_R8_11);
svc_hook h_216954, h_21aaac;

/* The touch stick (its base, and its knob: FUN_00219ab0's sprites) is never
 * drawn outside the iOS touch-layout editor (matches, loading screens, game
 * over, menu transitions): the Vita's stick and d-pad do its work everywhere. */
static int stick_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)h;
	(void)regs;
	(void)user;
	return !pad_all && !pad_editor() ? SVC_ANSWER : SVC_RUN;
}

/* The screen before a fight that says "You can change your character order."
 * (screen 0x11, its touch test FUN_00212bc8): its three touch buttons are
 * entries 41-43 of the round buttons' table (x 165, 240, 315, y 280), which a
 * touch turns into the pad bits L1+R1 (swap the second and third
 * characters), L1 and R1. Outside matches the Vita's L and R are L1 and R1,
 * so L, R and L+R change the order: the buttons are not drawn there either. */
static int order_screen(void)
{
	return fn_up(fn_at(0x212bc8), sceKernelGetProcessTimeWide());
}

static int sprite_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)h;
	(void)user;
	if (pad_all || pad_editor())
		return SVC_RUN;
	uint32_t from = (regs->lr & ~1u) - svc_rt(0);   /* the caller, link address */
	if (from < 0x2186a4 || from >= 0x21ae38)   /* FUN_002186a4 to FUN_0021aaac: the touch controls */
		return SVC_RUN;
	if (from >= 0x219ab0 && from < 0x219d30) {   /* FUN_00219ab0: the stick's knob */
		regs->r[0] = 0;
		return SVC_ANSWER;
	}
	/* FUN_002186a4 (pressed highlights) and FUN_00219d30 (buttons): screen
	 * 0/1 draws only gameplay pad buttons (matches, loading screens, menu
	 * transitions such as exiting Secret Factor, game over), and 0x11 draws
	 * only the three order buttons. Menu screens (0x0a..0x10, 0x18+) draw
	 * BACK/OK/color/assist buttons and stay visible; 0x219100..0x219ab0 is
	 * the blinking instruction text (TOUCH TO START, etc.). */
	if (from < 0x219100 || from >= 0x219d30) {
		uint32_t scr = *(volatile uint32_t *)(uintptr_t)svc_rt(PS2_SCREEN);
		if (scr <= 1 || scr == 0x11 || in_match() || order_screen()) {
			regs->r[0] = 0;
			return SVC_ANSWER;
		}
		return SVC_RUN;
	}
	if (!in_match() && !order_screen())
		return SVC_RUN;
	regs->r[0] = 0;
	return SVC_ANSWER;
}

/* ---- circle, the back button everywhere ----------------------------------------
 *
 * Outside matches circle goes back. Where it tapped a back item here, the
 * PS2 game does not see it (some screens read the pad too). The character
 * select (its screens' tests below; the color is chosen on a screen of its
 * own, so X and the other buttons still pick) gets a tap on its back button,
 * at the top right as on the iOS screens, and never sees circle. Elsewhere
 * on the PS2 game's screens circle held is triangle, the PS2 menus' back
 * (YOUR CHARACTERS, the GALLERY...); not on the order screen before a fight. */
enum { CIRCLE_GAME, CIRCLE_TRIANGLE, CIRCLE_NONE };

static int char_select(SceUInt64 now)
{
	static const uint32_t TESTS[] = { 0x213608, 0x2133d8, 0x2131a4, 0x212f9c };
	for (unsigned i = 0; i < sizeof(TESTS) / sizeof(TESTS[0]); i++)
		if (fn_up(fn_at(TESTS[i]), now))
			return 1;
	return 0;
}

/* what circle is for the PS2 game while it is held, decided when it is pressed */
static void circle_back(input_state *in, int what)
{
	static int mode;
	if (in->pressed & SCE_CTRL_CIRCLE)
		mode = what;
	if (!(in->held & SCE_CTRL_CIRCLE))
		mode = CIRCLE_GAME;
	if (mode == CIRCLE_GAME)
		return;
	uint32_t to = mode == CIRCLE_TRIANGLE ? SCE_CTRL_TRIANGLE : 0;
	in->held = (in->held & ~SCE_CTRL_CIRCLE) | to;
	if (in->pressed & SCE_CTRL_CIRCLE)
		in->pressed = (in->pressed & ~SCE_CTRL_CIRCLE) | to;
}

/* ---- every frame -------------------------------------------------------------- */

/* uikit_game_input (mvc2_input.c), every frame on the main thread: returns 1
 * when a list screen has the buttons this frame. */
int mvc2_menu_frame(input_state *in, double now_ms, int alert)
{
	(void)now_ms;
	if (screenlog) {
		log_screens();
		log_scene();
	}
	SceUInt64 now = sceKernelGetProcessTimeWide();
	const list_screen *list = NULL;
	const screen_fn *lf = NULL;
	for (int i = 0; i < NLISTS && !list; i++) {   /* in the table's order: a dialog before its page */
		const screen_fn *f = fn_at(LISTS[i].fn);
		if (fn_up(f, now)) {
			list = &LISTS[i];
			lf = f;
		}
	}
	int scene = *(volatile int32_t *)(uintptr_t)svc_rt(IOS_SCENE);
	int match = in_match();
	cl_ahead(scene, now);
	if (!alert && scene == SCENE_CMDLIST)
		cl_scroll(in);
	const int dlg = ios_dlg_up(now);
	const int busy = finger_busy();
	if (!alert && !busy) {
		if (dlg)
			ios_dlg_input(in);
		else if (scene > 1 && scene != SCENE_PS2)
			ios_input(scene, in);
		else if (fn_up(fn_at(0x2129fc), now) && (in->pressed & (SCE_CTRL_CROSS | SCE_CTRL_START)))
			finger_tap(440, 280);   /* the versus' stage and handicap screen (0x10; the pad moves the stage): OK */
		else if (fn_up(fn_at(RANK_TEST), now))
			rank_input(in);
		else if (yc_input(in, now))
			;
		else if (shop_input(in, now))
			;
		else if (list)
			list_input(list, lf, in);
		else if (fn_up(fn_at(0x21270c), now) && (in->pressed & (SCE_CTRL_CROSS | SCE_CTRL_START)))
			finger_tap(240, 160);   /* "touch to start", and the screens a touch anywhere skips */
		else if (!match && char_select(now) && (in->pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_SELECT)))
			finger_tap(BACK_X, BACK_Y);
		else if (!match && (in->pressed & SCE_CTRL_SELECT))
			finger_tap(BACK_X, BACK_Y);
	}
	int circle = CIRCLE_GAME;
	if (!alert && !match) {
		if (dlg || (!busy && finger_busy()) || char_select(now))
			circle = CIRCLE_NONE;
		else if (scene == SCENE_PS2 && !order_screen())
			circle = CIRCLE_TRIANGLE;
	}
	circle_back(in, circle);
	finger_frame(in);
	return !alert && list;
}

void mvc2_menu_install(void)
{
	screenlog = svc_switch_file("screenlog");
	int ok = 0;
	for (int i = 0; i < NFNS; i++) {
		screen_fn *f = &FNS[i];
		if (!svc_code_matches(f->addr, f->sig)) {
			tlog("menu: FUN_%08x mismatch: touch only", (unsigned)f->addr);
			continue;
		}
		f->h->addr = f->addr;
		f->h->nreloc = f->nreloc;
		f->h->name = "menu screen";
		f->h->before = screen_before;
		f->h->entry = f->entry;
		f->h->tramp_fn = f->tramp;
		if (svc_hook_install(f->h) == 0)
			ok++;
	}
	tlog("menu: screen hooks %d/%d", ok, NFNS);
	if (svc_code_matches(0x3d0fc, "f0b503af4df8048d41f65246")) {
		h_3d0fc.addr = 0x3d0fc;
		h_3d0fc.nreloc = 8;
		h_3d0fc.name = "your characters' grid";
		h_3d0fc.before = yc_before;
		h_3d0fc.entry = h_3d0fc_entry;
		h_3d0fc.tramp_fn = h_3d0fc_tramp;
		h_3d0fc.nolock = 1;
		svc_hook_install(&h_3d0fc);
	} else
		tlog("menu: FUN_0003d0fc mismatch: YOUR CHARACTERS d-pad from stage cell");

	if (svc_code_matches(0x224468, "f0b503af2de900054bf2d45a")) {
		h_224468.addr = 0x224468;
		h_224468.nreloc = 8;
		h_224468.name = "iOS dialog";
		h_224468.before = ios_dlg_before;
		h_224468.entry = h_224468_entry;
		h_224468.tramp_fn = h_224468_tramp;
		h_224468.nolock = 1;
		svc_hook_install(&h_224468);
	} else
		tlog("menu: FUN_00224468 mismatch: iOS dialogs touch only");

	pad_all = svc_switch_file("showpad");
	if (!svc_code_matches(0x216954, "f0b503af2de9000d2ded088b")) {
		tlog("menu: FUN_00216954 mismatch: all touch controls drawn");
		return;
	}
	h_216954.addr = 0x216954;
	h_216954.nreloc = 8;
	h_216954.name = "touch controls";
	h_216954.before = sprite_before;
	h_216954.entry = h_216954_entry;
	h_216954.tramp_fn = h_216954_tramp;
	svc_hook_install(&h_216954);
	if (!svc_code_matches(0x21aaac, "f0b503af2de9000d2ded068b")) {
		tlog("menu: FUN_0021aaac mismatch: touch stick drawn");
		return;
	}
	h_21aaac.addr = 0x21aaac;
	h_21aaac.nreloc = 8;
	h_21aaac.name = "touch stick";
	h_21aaac.before = stick_before;
	h_21aaac.entry = h_21aaac_entry;
	h_21aaac.tramp_fn = h_21aaac_tramp;
	svc_hook_install(&h_21aaac);
}
