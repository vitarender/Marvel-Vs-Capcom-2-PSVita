/* PS Vita controller mapping (Classic, iOS, Custom, Right Stick shortcuts, Rear Touch). */
#include <psp2/ctrl.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "input.h"
#include "log.h"
#include "services.h"

#define PAD_WORD 0x366f864
#define PS2_RUNNING 0x2d69bc   /* 1 while the PS2 game runs */
#define IN_MATCH 0x36b2004     /* 1 in a match (mvc2.c: SKIP_FIXED) */

enum {
	PAD_LEFT = 0x0001, PAD_RIGHT = 0x0002, PAD_UP = 0x0004, PAD_DOWN = 0x0008,
	PAD_CIRCLE = 0x0010, PAD_CROSS = 0x0020, PAD_TRIANGLE = 0x0040, PAD_SQUARE = 0x0080,
	PAD_START = 0x0100, PAD_L1 = 0x0200, PAD_R1 = 0x0400,
	PAD_SELECT = 0x1000, PAD_R2 = 0x2000, PAD_L2 = 0x4000,
	PAD_DIRS = PAD_LEFT | PAD_RIGHT | PAD_UP | PAD_DOWN,
	ASSIST = PAD_L1, ASSIST_FLICK = 0x100000,   /* up; << 1 down, << 2 left, << 3 right */
	SP = PAD_R2, SP_FLICK = 0x10000000,
};

#define VITA_L (SCE_CTRL_LTRIGGER | SCE_CTRL_L1)   /* L1 / R1: PS TV pads */
#define VITA_R (SCE_CTRL_RTRIGGER | SCE_CTRL_R1)

static const struct { uint32_t vita, pad; } MAP[] = {
	{ SCE_CTRL_LEFT, PAD_LEFT }, { SCE_CTRL_RIGHT, PAD_RIGHT }, { SCE_CTRL_UP, PAD_UP }, { SCE_CTRL_DOWN, PAD_DOWN },
	{ SCE_CTRL_CIRCLE, PAD_CIRCLE }, { SCE_CTRL_CROSS, PAD_CROSS },
	{ SCE_CTRL_TRIANGLE, PAD_TRIANGLE }, { SCE_CTRL_SQUARE, PAD_SQUARE },
	{ SCE_CTRL_START, PAD_START }, { SCE_CTRL_SELECT, PAD_SELECT },
	{ VITA_L, PAD_L1 }, { VITA_R, PAD_R1 },
};

#define CHORD_FRAMES 2         /* classic: frames a lone L or R waits for the other */

static uint32_t our_bits;      /* what the buttons set last frame */
static int ready;
static int ios_controls;       /* conf.ini controls=ios; else classic or custom */
static int custom_controls;    /* conf.ini controls=custom */
static uint8_t custom_map[MVC2_NBTN];   /* custom: MVC2_ACT_* per button */
static int chord;              /* ios: L and R were held together since both were last up */
static int lr_last, lr_out;    /* classic: L (1) and R (2) held last frame, and sent */
static int lr_wait;            /* classic: frames a lone L or R was held back */
static int lr_chord;           /* classic: L and R were held together since both were last up */

/* ---- custom: the buttons' actions ------------------------------------------------ */

const char *const mvc2_btn_key[MVC2_NBTN] = {
	"btn_square", "btn_triangle", "btn_cross", "btn_circle", "btn_l", "btn_r", "btn_rearl", "btn_rearr",
};
const uint8_t mvc2_btn_default[MVC2_NBTN] = {
	MVC2_ACT_LP, MVC2_ACT_HP, MVC2_ACT_LK, MVC2_ACT_HK, MVC2_ACT_A1, MVC2_ACT_A2, 0, 0,
};

static const struct { const char *name; unsigned act; uint32_t pad; } ACTS[] = {
	{ "lp", MVC2_ACT_LP, PAD_SQUARE }, { "hp", MVC2_ACT_HP, PAD_TRIANGLE },
	{ "lk", MVC2_ACT_LK, PAD_CROSS }, { "hk", MVC2_ACT_HK, PAD_CIRCLE },
	{ "a1", MVC2_ACT_A1, PAD_L1 }, { "a2", MVC2_ACT_A2, PAD_R1 },
};

unsigned mvc2_action_parse(const char *s, unsigned def)
{
	if (!s)
		return def;
	char buf[64];
	snprintf(buf, sizeof(buf), "%s", s);
	unsigned act = 0;
	int known = 0;
	for (char *tok = strtok(buf, "+ \t"); tok; tok = strtok(NULL, "+ \t")) {
		if (!strcasecmp(tok, "none")) {
			known = 1;
			continue;
		}
		for (unsigned i = 0; i < sizeof(ACTS) / sizeof(ACTS[0]); i++)
			if (!strcasecmp(tok, ACTS[i].name)) {
				act |= ACTS[i].act;
				known = 1;
			}
	}
	return known ? act : def;
}

const char *mvc2_action_conf(unsigned act, char *buf, unsigned n)
{
	size_t len = 0;
	buf[0] = 0;
	for (unsigned i = 0; i < sizeof(ACTS) / sizeof(ACTS[0]); i++)
		if (act & ACTS[i].act)
			len += snprintf(buf + len, len < n ? n - len : 0, "%s%s", len ? "+" : "", ACTS[i].name);
	if (!len)
		snprintf(buf, n, "none");
	return buf;
}

/* custom: the actions of the buttons held */
static unsigned custom_actions(const input_state *in)
{
	static const uint32_t VITA[MVC2_BTN_REAR_L] = {
		SCE_CTRL_SQUARE, SCE_CTRL_TRIANGLE, SCE_CTRL_CROSS, SCE_CTRL_CIRCLE, VITA_L, VITA_R,
	};
	unsigned act = 0;
	for (int i = 0; i < MVC2_BTN_REAR_L; i++)
		if (in->held & VITA[i])
			act |= custom_map[i];
	if (in->rear & INPUT_REAR_LEFT)
		act |= custom_map[MVC2_BTN_REAR_L];
	if (in->rear & INPUT_REAR_RIGHT)
		act |= custom_map[MVC2_BTN_REAR_R];
	return act;
}

/* ---- the game's control type ----------------------------------------------------
 * The iOS game has two control types, picked in the pause menu's BUTTON
 * CONFIG (TYPE A / TYPE B) and kept in its settings block at 0x2bd6b4 (+8:
 * 0 A, 1 B; the iPhone's default is B), which the save keeps:
 *   A: the consoles' buttons, four attacks and two assists (L1, R1);
 *   B: punch, kick, one assist button and SP (R2), with flicks.
 * FUN_002112cc lays the touch buttons out from the block and hands the type
 * to the PS2 game (one byte per player at 0x2c10cc), and a match's start
 * sets each player's again with FUN_002129a0(player, type) (its messages:
 * "AITE pad_type A" / "B"). conf.ini's controls decides the type, whatever
 * BUTTON CONFIG or the save chose: classic is TYPE A, ios TYPE B. */
#define PAD_SETTINGS 0x2bd6b4
#define IOS_DISP_MODE 0x36b2c64   /* Pass 2 quad mode: 0=456x320, 1=480x320 full, 2=360x252 small */
enum { PAD_TYPE_A = 0, PAD_TYPE_B = 1 };

SVC_HOOK_CODE(h_2112cc, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush\t{r8, r10, r11}\n");
SVC_HOOK_CODE(h_2129a0, "\tpush\t{r4, r5, r7, lr}\n\tmov\tr4, r1\n\tmov\tr5, r0\n\tadd\tr7, sp, #8\n");
svc_hook h_2112cc, h_2129a0;

static int pad_type(void)
{
	return ios_controls ? PAD_TYPE_B : PAD_TYPE_A;
}

/* FUN_002112cc, the touch buttons laid out: the type first, and for TYPE A
 * its own buttons shown (Square and Cross, the light punch and kick, and
 * assist 2: flags +0x20, +0x2c and +0x5c), as leaving BUTTON CONFIG on
 * TYPE A does */
static int layout_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)h;
	(void)regs;
	(void)user;
	volatile uint8_t *s = (volatile uint8_t *)(uintptr_t)svc_rt(PAD_SETTINGS);
	s[8] = (uint8_t)pad_type();
	s[0x8c] = 1;   /* keep iOS screen size FULL so our screen=wide|stretched|original owns the layout */
	if (pad_type() == PAD_TYPE_A)
		s[0x20] = s[0x2c] = s[0x5c] = 1;
	return SVC_RUN;
}

/* FUN_002129a0(player, type) at a match's start */
static int pad_type_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)h;
	(void)user;
	static int said;
	if (regs->r[1] <= PAD_TYPE_B) {   /* others: the game's own complaint stays */
		if (!said++)
			tlog("mvc2: player %u pad type %s (requested %s)", (unsigned)regs->r[0],
			     pad_type() == PAD_TYPE_A ? "A" : "B", regs->r[1] == PAD_TYPE_A ? "A" : "B");
		regs->r[1] = (uint32_t)pad_type();
	}
	return SVC_RUN;
}

/* ---- classic: the iOS command helper off ----------------------------------------
 * FUN_0023599c (the match state FUN_00076e00 calls it every frame for player
 * 1, and for player 2 when both are human) turns the iPhone's buttons and
 * flicks into commands. It also makes forward + an assist button a snapback
 * whenever a level of the gauge is there (the iPhone's flick toward the
 * opponent), with the forward remembered for 8 to 30 frames (Vita3K training,
 * 2026-11-08: forward + L1 and forward + R1 snapped back; back + L1, L1 alone
 * and the assist pressed 30 frames after letting go of forward called the
 * assist). A tester saw walking forward and calling an assist spend a level.
 * With classic controls it does not run: the PS2 game reads the pad as the
 * consoles do (a snapback is down, down-forward, forward + assist), and L + R
 * are A1 + A2. */
SVC_HOOK_CODE(h_23599c, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush\t{r8, r10, r11}\n");
svc_hook h_23599c;
static int helper_off;   /* classic and FUN_0023599c hooked */

static int helper_before(svc_hook *h, svc_regs *regs, uint32_t *user)
{
	(void)h;
	(void)regs;
	(void)user;
	return helper_off ? SVC_ANSWER : SVC_RUN;
}

svc_hook h_23599c = {
	.addr = 0x23599c, .nreloc = 8, .name = "input:iosCommands", .before = helper_before,
	.entry = h_23599c_entry, .tramp_fn = h_23599c_tramp, .nolock = 1,
};

svc_hook h_2112cc = {
	.addr = 0x2112cc, .nreloc = 8, .name = "input:padLayout", .before = layout_before,
	.entry = h_2112cc_entry, .tramp_fn = h_2112cc_tramp,
};
svc_hook h_2129a0 = {
	.addr = 0x2129a0, .nreloc = 8, .name = "input:padType", .before = pad_type_before,
	.entry = h_2129a0_entry, .tramp_fn = h_2129a0_tramp,
};

void mvc2_input_install(void)
{
	const char *c = svc_option_text("controls");
	ios_controls = c && !strcasecmp(c, "ios");
	custom_controls = c && !strcasecmp(c, "custom");
	if (c && !ios_controls && !custom_controls && strcasecmp(c, "classic"))
		tlog("mvc2: controls=%s invalid: classic", c);
	tlog("mvc2: match controls %s", ios_controls ? "ios (TYPE B)" : custom_controls ? "custom (TYPE A)"
	                                                                                : "classic (TYPE A)");
	if (custom_controls) {
		int rear = 0;
		char line[256], one[40];
		size_t len = 0;
		for (int i = 0; i < MVC2_NBTN; i++) {
			custom_map[i] = (uint8_t)mvc2_action_parse(svc_option_text(mvc2_btn_key[i]), mvc2_btn_default[i]);
			if (i >= MVC2_BTN_REAR_L && custom_map[i])
				rear = 1;
			len += snprintf(line + len, len < sizeof(line) ? sizeof(line) - len : 0, " %s=%s",
			                mvc2_btn_key[i] + 4, mvc2_action_conf(custom_map[i], one, sizeof(one)));
		}
		tlog("mvc2: custom buttons:%s", line);
		input_rear(rear);   /* the rear panel read only when a zone does something */
	}
	if (svc_code_matches(0x2112cc, "f0b503af2de9000d2ded088b") && svc_code_matches(0x2129a0, "b0b50c46054602af022c0ed3")) {
		if (svc_hook_install(&h_2112cc) < 0 || svc_hook_install(&h_2129a0) < 0)
			tlog("mvc2: control type hooks failed: BUTTON CONFIG TYPE unchanged");
	} else
		tlog("mvc2: FUN_002112cc / FUN_002129a0 mismatch: BUTTON CONFIG TYPE unchanged");
	if (!ios_controls) {
		if (svc_code_matches(0x23599c, "f0b503af2de9000de2b06c46") && svc_hook_install(&h_23599c) == 0)
			helper_off = 1;
		else
			tlog("mvc2: FUN_0023599c mismatch: iOS command helper on");
	}
	ready = 1;
}

/* classic: what L (1) and R (2) send this frame, from those held; 3 is both
 * (the Variable Combination) */
static int classic_lr(int lr)
{
	int out;
	if (lr == 3 || (lr_chord && lr)) {
		out = lr == 3 ? 3 : 0;     /* both, or one still held after both: no assist of its own */
		lr_chord = 1;
	} else if (lr && !(lr_out & lr) && lr_wait < CHORD_FRAMES) {
		out = 0;                   /* a lone one not sent yet: its partner may follow */
		lr_wait++;
	} else if (!lr && lr_last && !lr_out && !lr_chord)
		out = lr_last;             /* let go while it waited: sent now, for a frame */
	else
		out = lr;
	if (!lr) {
		lr_wait = 0;
		lr_chord = 0;
	}
	lr_last = lr;
	lr_out = out;
	return out;
}

int mvc2_in_match(void)
{
	return ready && *(volatile int32_t *)(uintptr_t)svc_rt(PS2_RUNNING) == 1
	    && *(volatile int32_t *)(uintptr_t)svc_rt(IN_MATCH) != 0;
}

static int in_match(void)
{
	return mvc2_in_match();
}

/* The flick of the direction held (up, down, left, right first), as a shift
 * of the button's first flick bit; -1: none. */
static int flick(uint32_t held)
{
	if (held & SCE_CTRL_UP)
		return 0;
	if (held & SCE_CTRL_DOWN)
		return 1;
	if (held & SCE_CTRL_LEFT)
		return 2;
	if (held & SCE_CTRL_RIGHT)
		return 3;
	return -1;
}

int mvc2_menu_frame(input_state *in, double now_ms, int alert);
int mvc2_in_pause_menu(void);

/* Pace d-pad directions into short pulses while a pause / training menu is up,
 * so a brief tap moves one row instead of triggering the PS2 pad's fast repeat. */
static uint32_t pause_dir_bits(const input_state *in, int in_pause)
{
	static const struct { uint32_t vita, pad; } D[4] = {
		{ SCE_CTRL_UP, PAD_UP }, { SCE_CTRL_DOWN, PAD_DOWN },
		{ SCE_CTRL_LEFT, PAD_LEFT }, { SCE_CTRL_RIGHT, PAD_RIGHT },
	};
	static int pulse[4];
	if (!in_pause) {
		for (int i = 0; i < 4; i++)
			pulse[i] = 0;
		return 0;
	}
	uint32_t out = 0;
	for (int i = 0; i < 4; i++) {
		if (input_repeat(in, D[i].vita))
			pulse[i] = 2;
		if (pulse[i] > 0) {
			out |= D[i].pad;
			pulse[i]--;
		}
	}
	return out;
}

void uikit_game_input(input_state *in, double now_ms, int alert)
{
	if (!ready)
		return;
	mvc2_menu_frame(in, now_ms, alert);   /* first: in the menus it may make circle triangle (their back) */
	uint32_t bits = 0;
	int in_pause = !alert && mvc2_in_pause_menu();
	if (!alert) {                  /* an alert box has the buttons */
		for (unsigned i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++)
			if (in->held & MAP[i].vita)
				bits |= MAP[i].pad;
		if (in_pause)
			bits = (bits & ~PAD_DIRS) | pause_dir_bits(in, 1);
		else
			pause_dir_bits(in, 0);
		int lr = in->held & (VITA_L | VITA_R);
		if (!lr)
			chord = 0;
		if (!ios_controls && in_match()) {
			/* classic: L1 assist 1, R1 assist 2, both the Variable Combination;
			 * custom: the buttons' own actions, the assists through the same wait */
			int lr = ((in->held & VITA_L) ? 1 : 0) | ((in->held & VITA_R) ? 2 : 0);
			if (custom_controls) {
				unsigned act = custom_actions(in);
				bits &= ~(uint32_t)(PAD_SQUARE | PAD_TRIANGLE | PAD_CROSS | PAD_CIRCLE);
				for (unsigned i = 0; i < 4; i++)   /* the attacks; the assists below */
					if (act & ACTS[i].act)
						bits |= ACTS[i].pad;
				lr = ((act & MVC2_ACT_A1) ? 1 : 0) | ((act & MVC2_ACT_A2) ? 2 : 0);
			}
			if (!in_pause) {
				/* right stick: up = LP+HP (double punch), down = LK+HK (double kick) */
				if (in->ry < 48)
					bits |= PAD_SQUARE | PAD_TRIANGLE;
				else if (in->ry > 208)
					bits |= PAD_CROSS | PAD_CIRCLE;
			}
			int out = classic_lr(lr);
			bits &= ~(PAD_L1 | PAD_R1);
			if (out == 3)   /* the Variable Combination: A1 + A2, or with the helper the assist's down flick */
				bits |= helper_off ? PAD_L1 | PAD_R1 : ASSIST_FLICK << 1;
			else if (out == 1)
				bits |= PAD_L1;
			else if (out == 2)
				bits |= PAD_R1;
		} else if (in_match() && lr) {
			bits &= ~(PAD_L1 | PAD_R1);
			if ((in->held & VITA_L) && (in->held & VITA_R))
				chord = 1;
			if (chord) {
				/* L and R: the portrait's L2; the directions stay moves */
				if ((in->held & VITA_L) && (in->held & VITA_R))
					bits |= PAD_L2;
			} else {
				/* assist and SP; a direction held is their flick */
				int dir = flick(in->held);
				if (dir >= 0)
					bits &= ~PAD_DIRS;
				if (in->held & VITA_L)
					bits |= dir < 0 ? ASSIST : (uint32_t)ASSIST_FLICK << dir;
				if (in->held & VITA_R)
					bits |= dir < 0 ? SP : (uint32_t)SP_FLICK << dir;
			}
		}
		/* opposite directions cancel, as on a d-pad */
		if ((bits & (PAD_LEFT | PAD_RIGHT)) == (PAD_LEFT | PAD_RIGHT))
			bits &= ~(PAD_LEFT | PAD_RIGHT);
		if ((bits & (PAD_UP | PAD_DOWN)) == (PAD_UP | PAD_DOWN))
			bits &= ~(PAD_UP | PAD_DOWN);
	}
	/* every frame: the game clears the word when its screen mode changes (FUN_0021ec70) */
	volatile uint32_t *word = (volatile uint32_t *)(uintptr_t)svc_rt(PAD_WORD);
	*word = (*word & ~our_bits) | bits;
	our_bits = bits;
	/* force iOS Pass 2 quad to FULL (480x320) even if an old save had SMALL (360x252) */
	volatile uint32_t *dmode = (volatile uint32_t *)(uintptr_t)svc_rt(IOS_DISP_MODE);
	if (*dmode != 1)
		*dmode = 1;
}
