/* Marvel vs. Capcom 2 core patches, 60 FPS pacing, and game speed control. */
#include <kubridge.h>

#include <stdint.h>
#include <strings.h>

#include "gl/gles.h"
#include "imports.h"   /* GUEST_CALL */
#include "log.h"
#include "macho.h"
#include "objc.h"
#include "services.h"
#include "uikit/uikit.h"

/* ---- code patches ---------------------------------------------------------------
 *
 * The game's file layer treats an NSFileHandle as a POSIX-style int handle:
 * FUN_000253a4 (read a bundle file) and FUN_00025534 (its size) test the
 * result of FUN_0021c1c0 (open) with `cmp r4, #0; blt fail`. On iOS heap
 * objects lie below 0x80000000; the port's newlib heap is at 0x81000000 and
 * up, so every handle looked negative: no game data was ever read, and the
 * stage loader then decompressed an empty archive (FUN_000c52ec ran away
 * over 12 MB of __DATA). The open returns nil (0) on failure, so the branch
 * becomes `beq`.
 */
typedef struct { uint32_t link; uint16_t old, patched; const char *what; } patch16;

static const patch16 patches[] = {
	{ 0x25404, 0xdb09, 0xd009, "FUN_000253a4: open failed only when nil" },
	{ 0x2558c, 0xdb08, 0xd008, "FUN_00025534: open failed only when nil" },
};

static void apply_patches(void)
{
	for (unsigned i = 0; i < sizeof(patches) / sizeof(patches[0]); i++) {
		const patch16 *p = &patches[i];
		uint16_t *at = (uint16_t *)(uintptr_t)svc_rt(p->link);
		if (*at != p->old) {
			tlog("mvc2: patch 0x%x mismatch: 0x%04x, expected 0x%04x: skipped (%s)", (unsigned)p->link, *at, p->old, p->what);
			continue;
		}
		kuKernelCpuUnrestrictedMemcpy(at, &p->patched, 2);
		kuKernelFlushCaches(at, 2);
	}
}

/* ---- the match speed: Normal, Turbo 1, Turbo 2 (conf.ini "gamespeed") ----------
 *
 * The game's GAME OPTION row 3 (FUN_0002ce90) is GAME SPEED: 0 FREE, 1
 * TURBO 1, 2 TURBO 2 (the byte at 0x5d1601; 2 by default, FUN_000319cc).
 * Each match copies it to G+0x49 (FUN_00031d7c); with FREE each player
 * picks NORMAL (0) or TURBO (1) at the character select (FUN_0018f440),
 * else the option is the speed (FUN_00190090). The speed in effect is G+0x8d
 * (G = *(*0x298480)), and only FUN_00200e10 and FUN_00201c14 read it, when a
 * round starts: they set the round's step to 6 (NORMAL), 4 (TURBO 1) or 2
 * (TURBO 2). The iOS version ran arcade matches at 40 PS2 frames a second
 * with TURBO 2; at 60 ("fullspeed") TURBO 2 is fast, and NORMAL is the speed
 * of the arcade and the PS2.
 *
 * "gamespeed=normal" (or turbo1, turbo2) sets G+0x8d right before those two
 * read it, whatever the option or the players chose. "gamespeed=ios" takes
 * the extra steps away instead (below). Unset (or "free",
 * "game"): the game's choice. The saved option is not changed; with FREE the
 * character select still asks, and the answer is not used. */
#define GAME_PTR_SLOT 0x298480
#define G_SPEED 0x8d

static int speed_forced = -1;   /* 0 NORMAL, 1 TURBO 1, 2 TURBO 2; -1 the game's */

static int speed_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)r;
	(void)user;
	uint32_t at = *(volatile uint32_t *)(uintptr_t)svc_rt(GAME_PTR_SLOT);
	uint8_t *g = at ? (uint8_t *)(uintptr_t)*(volatile uint32_t *)(uintptr_t)at : NULL;
	if (g && speed_forced >= 0)
		*(volatile uint8_t *)(g + G_SPEED) = (uint8_t)speed_forced;
	return SVC_RUN;
}

SVC_HOOK_CODE(h_200e10, "\tldrh\tr1, [r0, #0x12]\n\tsubs\tr1, r1, #1\n\tstrh\tr1, [r0, #0x12]\n\tsxth\tr1, r1\n");
svc_hook h_200e10 = {
	.addr = 0x200e10, .nreloc = 8, .name = "mvc2:roundSpeed", .before = speed_before,
	.entry = h_200e10_entry, .tramp_fn = h_200e10_tramp, .nolock = 1,
};
SVC_HOOK_CODE(h_201c14, "\tmovw\tr2, #0x685a\n\tmovs\tr1, #6\n\tmovt\tr2, #9\n");
svc_hook h_201c14 = {
	.addr = 0x201c14, .nreloc = 10, .name = "mvc2:roundSpeed2", .before = speed_before,
	.entry = h_201c14_entry, .tramp_fn = h_201c14_tramp, .nolock = 1,
};

/* "gamespeed=ios": the match state FUN_00076e00 runs once a PS2 frame; it
 * runs the game's logic step (FUN_00201c5c ... FUN_00072c64) once, and once
 * more every S+0x30 frames (S = *0x682f24 = 0x68a884; S+0x31 the count, S+0x32
 * 0xff in the extra step): that extra step is the speed. The round start
 * sets S+0x30 from G+0x8d (6 NORMAL, 4 TURBO 1, 2 TURBO 2, FUN_00200e10 /
 * FUN_00201c14; a match starts at 6, FUN_00200abc / FUN_00200b74) and the
 * round's end sets 0 (FUN_0020181c). So at 60 PS2 frames a second NORMAL is
 * 70 steps a second, TURBO 1 75, TURBO 2 90; the iOS version's arcade mode
 * was 40 frames a second in TURBO 2: 60 steps a second, three a frame drawn
 * at 20. With 0 here every frame is one step: 60 steps a second, the iOS
 * speed, and every frame shown is one step (the extra steps are not drawn,
 * so the turbos also skip frames). */
#define SPEED_STATE 0x682f24   /* the match's speed block S */
#define SPEED_IOS 3

static int speed_ios_on;

static int match_frame_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)r;
	(void)user;
	mvc2_cheats_tick();
	if (!speed_ios_on)
		return SVC_RUN;
	uint32_t s = *(volatile uint32_t *)(uintptr_t)svc_rt(SPEED_STATE);
	if (!s)
		return SVC_RUN;
	volatile uint8_t *period = (volatile uint8_t *)(uintptr_t)(s + 0x30);
	static int told;
	if (*period && told < 3) {
		told++;
		tlog("mvc2: gamespeed=ios: extra step every %u frames; none", (unsigned)*period);
	}
	*period = 0;   /* no extra step */
	return SVC_RUN;
}

SVC_HOOK_CODE(h_76e00, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tstr\tr8, [sp, #-4]!\n");
svc_hook h_76e00 = {
	.addr = 0x76e00, .nreloc = 8, .name = "mvc2:matchFrame", .before = match_frame_before,
	.entry = h_76e00_entry, .tramp_fn = h_76e00_tramp, .nolock = 1,
};

static int match_frame_hooked;

static void match_frame_install(void)
{
	if (match_frame_hooked)
		return;
	if (!svc_code_matches(0x76e00, "f0b503af4df8048d41f26c60") || svc_hook_install(&h_76e00) != 0) {
		tlog("mvc2: FUN_00076e00 mismatch: matchFrame hook off");
		return;
	}
	match_frame_hooked = 1;
}

static void gamespeed_install(void)
{
	const char *v = svc_option_text("gamespeed");
	if (!v || !*v || !strcasecmp(v, "free") || !strcasecmp(v, "game"))
		return;
	int s = !strcasecmp(v, "normal") ? 0 : !strcasecmp(v, "turbo1") || !strcasecmp(v, "turbo") ? 1
	      : !strcasecmp(v, "turbo2") ? 2 : !strcasecmp(v, "ios") || !strcasecmp(v, "smooth") ? SPEED_IOS : -1;
	if (s < 0) {
		tlog("mvc2: gamespeed=%s unknown: ignored", v);
		return;
	}
	if (s == SPEED_IOS) {
		if (!match_frame_hooked) {
			tlog("mvc2: FUN_00076e00 mismatch: gamespeed=ios off");
			return;
		}
		speed_ios_on = 1;
		tlog("mvc2: gamespeed=%s, "
		     "1 step/frame", v);
		return;
	}
	if (!svc_code_matches(0x200e10, "418a0139418209b200292edc") ||
	    !svc_code_matches(0x201c14, "46f65a020621c0f2090280f8")) {
		tlog("mvc2: FUN_00200e10/FUN_00201c14 mismatch: gamespeed off");
		return;
	}
	speed_forced = s;
	if (svc_hook_install(&h_200e10) != 0 || svc_hook_install(&h_201c14) != 0) {
		tlog("mvc2: gamespeed: hook failed");
		return;
	}
	static const char *const name[3] = { "NORMAL", "TURBO 1", "TURBO 2" };
	tlog("mvc2: speed %s (gamespeed=%s)", name[s], v);
}

/* ---- the CAPCOM logo at the start, left out (conf.ini "skiplogo"; on by default) -
 *
 * Before the PS2 game starts, the iOS launcher shows its CAPCOM logo
 * (resourcelauncher/CapcomLogo.png, texture 8 of the table at 0x2d24bc). Its
 * scene is FUN_00232d54, scene 2 of the table at 0x2d2e04 (FUN_00232278 runs
 * scene *0x3cfa018; *0x3cfa01c is the scene's step). The first time
 * (*0x3cf9fe5 0) step 0 writes the version text and a setting, shows the
 * logo's sprite (0x3cfa2ec) and fades in for 20 frames; it holds 30, fades
 * out for 20 (FUN_00226a30 / FUN_00226a58; the fade's state *0x36b1ff4: 1 in,
 * 2 out, 3 black, which FUN_00226ac0 leaves after a fade out), hides the
 * sprite, and step 5 sets *0x3cf9fe5 and goes to scene 17 at its step 2,
 * which starts the launcher and with it the PS2 game. About 3.5 s at the
 * launcher's 20 frames a second.
 *
 * Here the first call runs step 0 as the game does, hides the sprite at
 * once, leaves the fade as a fade out leaves it (black, until FUN_00226a80
 * clears it right before the PS2 game starts: 0x232054) and runs step 5:
 * the same scenes follow, in the same frame, and nothing of the logo is
 * drawn. "skiplogo=0" in conf.ini shows it. */
#define LOGO_SHOWN 0x3cf9fe5    /* u8: 1 once the logo was shown */
#define LOGO_STEP 0x3cfa01c     /* the scene's step */
#define LOGO_SPRITE 0x3cfa2ec
#define FADE_ON 0x36b1ff0       /* u8: a fade runs */
#define FADE_STATE 0x36b1ff4    /* 0 none, 1 in, 2 out, 3 black; then its two frame counts */

static uint32_t fn_2230a4;   /* FUN_002230a4(sprite, shown) */

static int logo_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)user;
	volatile uint32_t *step = (volatile uint32_t *)(uintptr_t)svc_rt(LOGO_STEP);
	if (*(volatile uint8_t *)(uintptr_t)svc_rt(LOGO_SHOWN) || *step != 0)
		return SVC_RUN;
	static const uint32_t none[1];
	svc_hook_call_original(h, none, 1);   /* step 0 (and step 1's first test) */
	GUEST_CALL(fn_2230a4, svc_rt(LOGO_SPRITE), 0);   /* hidden, as step 4 hides it */
	volatile uint32_t *f = (volatile uint32_t *)(uintptr_t)svc_rt(FADE_STATE);
	f[0] = 3;
	f[1] = 0;
	f[2] = 0;
	*(volatile uint8_t *)(uintptr_t)svc_rt(FADE_ON) = 0;
	*step = 5;
	svc_hook_call_original(h, none, 1);   /* step 5 */
	r->r[0] = 1;
	r->r[1] = 0;
	return SVC_ANSWER;
}

SVC_HOOK_CODE(h_232d54, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tstr\tr8, [sp, #-4]!\n");
svc_hook h_232d54 = {
	.addr = 0x232d54, .nreloc = 8, .name = "mvc2:capcomLogo", .before = logo_before,
	.entry = h_232d54_entry, .tramp_fn = h_232d54_tramp, .nolock = 1,
};

/* the code the skip stands for: all of FUN_00232d54, the fade's start, test,
 * end and draw, FUN_002230a4 and the scene runner FUN_00232278 */
static const struct {
	uint32_t at;
	const char *hex;
} logo_code_sigs[] = {
	{ 0x232d54, "f0b503af4df8048d81b047f2" }, { 0x232d60, "7625c0f2ac357d44e86b0528" }, { 0x232d6c, "00f26b80dfe800f003414951" },
	{ 0x232d78, "5661687901280ed10120eff7" }, { 0x232d84, "effa7f20dcf740fc7f20dcf7" }, { 0x232d90, "97fc7f20dcf770fc0420a863" },
	{ 0x232d9c, "53e0f3f7cbf94ef2fe26c0f2" }, { 0x232da8, "08064ff001087e44c0f8e480" }, { 0x232db4, "06f10804204618f0a4ed2044" },
	{ 0x232dc0, "4af221630021c0f2020300f8" }, { 0x232dcc, "021c06f1130000907b4405f1" }, { 0x232dd8, "18000021202218f0dae905f5" },
	{ 0x232de4, "43700121f0f75cf91420f3f7" }, { 0x232df0, "1ffec5f83c80f3f74ffe20bb" }, { 0x232dfc, "1e2068610220e8631fe06869" },
	{ 0x232e08, "012802db0138686119e00320" }, { 0x232e14, "e8631420f3f71efe0420e863" }, { 0x232e20, "f3f73afe78b905200021e863" },
	{ 0x232e2c, "05f54370f0f738f907e00120" }, { 0x232e38, "1122687102210020aa63e963" }, { 0x232e44, "2864012001b05df8048bf0bd" },
	{ 0x226a30, "01280fdb4bf2b051c0f24831" }, { 0x226a58, "012810db4bf28851c0f24831" }, { 0x226a98, "4bf24c50c0f2483078440078" },
	{ 0x226ac0, "4bf22450c0f248307844c168" }, { 0x226af4, "90b54bf2ec4201afc0f24832" }, { 0x2230a4, "00281cbfd0f8c420002a03d1" },
	{ 0x232278, "80b547f658506f46c0f2ac30" },
};

static void logo_install(void)
{
	if (!svc_switch_file("skiplogo")) {
		tlog("mvc2: skiplogo off");
		return;
	}
	for (unsigned i = 0; i < sizeof(logo_code_sigs) / sizeof(logo_code_sigs[0]); i++)
		if (!svc_code_matches(logo_code_sigs[i].at, logo_code_sigs[i].hex)) {
			tlog("mvc2: 0x%x mismatch: skiplogo off",
			     (unsigned)logo_code_sigs[i].at);
			return;
		}
	/* scene 2 of the table is FUN_00232d54 */
	if (*(volatile uint32_t *)(uintptr_t)svc_rt(0x2d2e0c) != (svc_rt(0x232d54) | 1)) {
		tlog("mvc2: launcher scene 2 not FUN_00232d54: skiplogo off");
		return;
	}
	fn_2230a4 = svc_rt(0x2230a4) | 1;
	if (svc_hook_install(&h_232d54) == 0)
		tlog("mvc2: skiplogo on");
}

/* ---- 60 frames a second, full speed (conf.ini "60fps", "fullspeed"; on by default)
 *
 * MarvelCap2Us is game 4 of a Capcom engine that runs several
 * PS2 games (the table at 0x283190 holds a row per game). The game draws a
 * frame every displayFrameInterval vertical blanks (an EAGLView ivar:
 * -drawView: presents once (interval - 0.5) / 60 s have passed) and runs N
 * PS2 frames for each frame drawn (FUN_00226e88: the PS2 thread draws, and
 * waits for the system thread, only on every N-th). N is displayFrameInterval
 * (FUN_00226894) while SKIP_FIXED is 0, else SKIP_N.
 *
 * The PS2 thread sets the interval from its row when it starts (FUN_002268e8
 * from sub_226eec): 3 for this game, so it draws 20 frames a second. Outside
 * matches N follows the interval: 60 PS2 frames a second. In matches the PS2
 * code sets SKIP_FIXED, and SKIP_N to 2 (40 PS2 frames a second: arcade
 * mode) or 3 (60: VS MODE, FUN_0002c524). The iOS screens before the PS2
 * game starts stay at the nib's interval of 2.
 *
 * "fullspeed": matches run at 60 PS2 frames a second too, as on the PS2 (in
 * matches N becomes the interval). "matchspeed=S" (conf.ini, with 60fps):
 * matches run at S PS2 frames a second instead (30 to 60; 40 is the iOS
 * arcade mode's speed), each one drawn: S frames a second on screen.
 *
 * "60fps": while the PS2 game runs, each frame drawn is one PS2 frame (N 1)
 * and frames are drawn as often as the game's speed asks: every vertical
 * blank at 60 PS2 frames a second, two of three at 40. The game speed stays
 * the same. The interval becomes 1; on a vertical blank that may not draw,
 * the view's PrevFrameTime becomes now, so -drawView: finds that less than
 * (1 - 0.5) / 60 s passed. A rate above 60 keeps the game's own values.
 *
 * A value the game writes is seen as a change from what this wrote last and
 * taken as the game's wish. Runs on the main thread right before each
 * -drawView: (quartz.c's CADisplayLink calls it). */
#define PS2_RUNNING 0x2d69bc   /* 1 while the PS2 thread runs (FUN_00226c0c to FUN_00226d68) */
#define PS2_MODE 0x36b2000     /* the mode table's index (FUN_00226b5c) */
#define SKIP_FIXED 0x36b2004
#define SKIP_N 0x2bd9bc

static struct {
	int on;                      /* the 60fps switch; else only the view is found (for fpslog) */
	int full;                    /* the fullspeed switch */
	volatile int32_t *interval;  /* the EAGLView's displayFrameInterval; NULL until found */
	volatile double *prev_time;  /* its PrevFrameTime (CFAbsoluteTime of the last frame drawn) */
	int32_t want_i, set_i;       /* the game's value, what this wrote last */
	int32_t want_n, set_n;
	int32_t credit;              /* frames that may be drawn, in 1/60 of a frame */
	int32_t speed;               /* matchspeed: PS2 frames a second in matches; 0: not set */
	uint32_t presented;          /* gles_frames_presented() at the last callout */
} fps60 = { 0, 0, NULL, NULL, 0, -1, 0, -1, 0, 0, 0 };

static volatile int32_t *word_at(uint32_t link) { return (volatile int32_t *)(uintptr_t)svc_rt(link); }

double ios_cfabsolute_time(void);

/* the EAGLView's ivars; 0 until the app delegate has its glView */
static int find_view(void)
{
	id app = MSG(CLS("UIApplication"), S("sharedApplication"));
	id delegate = app ? MSG(app, S("delegate")) : 0;
	id view = delegate && objc_responds(delegate, S("glView")) ? MSG(delegate, S("glView")) : 0;
	int off_i = view ? class_ivar_offset(object_class(view), "displayFrameInterval") : 0;
	int off_t = view ? class_ivar_offset(object_class(view), "PrevFrameTime") : 0;
	if (off_i <= 0 || off_t <= 0)
		return 0;
	tlog("mvc2: %s: displayFrameInterval +%d, PrevFrameTime +%d", object_class_name(view), off_i, off_t);
	fps60.prev_time = (volatile double *)(uintptr_t)(view + off_t);
	fps60.interval = (volatile int32_t *)(uintptr_t)(view + off_i);
	return 1;
}

/* Online versus: the PS2 game's loop FUN_00075d74 runs the
 * net step when the frame counter is 0 (once a frame drawn) and then sets N
 * (FUN_00226edc, the call at 0x75eaa) from the host's option 5, which the
 * host switches between 2 and 3 each step and the pads carry to the other
 * console. Those writes came after the pacing's, once a step: N stayed 2 or
 * 3 with a frame drawn every blank, 150 PS2 frames a second. With 60fps that
 * write is dropped: N stays the pacing's 1, every PS2 frame is a net step on
 * both consoles alike, and the game's wish becomes the interval (60 PS2
 * frames a second). */
#define NET_STEP_SET_N 0x75eae   /* the return address of the call at 0x75eaa */
#define NET_FRAME 0x4ead58       /* the versus netcode's frame ("now_frame" of its messages) */

void ios_rand_probe(uint32_t *seed, uint32_t *by_seeder, uint32_t *by_others);   /* sys/crt.c */

static int net_skip_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	if ((r->lr & ~1u) != svc_rt(NET_STEP_SET_N))
		return SVC_RUN;
	static int told;
	if (!told) {
		told = 1;
		tlog("mvc2: online versus: N 1 (game N %d)", (int)r->r[0]);
	}
	/* the sync probe: both consoles log at the same net frames, so their
	 * lines compare (the same frame must show the same seed and counts) */
	static int32_t last_frame = -1;
	int32_t frame = *(volatile int32_t *)(uintptr_t)svc_rt(NET_FRAME);
	if (frame != last_frame && frame > 0 && frame % 600 == 0) {
		uint32_t seed, mine, others;
		ios_rand_probe(&seed, &mine, &others);
		tlog("netsync: frame %d seed %08x seeder %u others %u", (int)frame,
		     (unsigned)seed, (unsigned)mine, (unsigned)others);
	}
	last_frame = frame;
	if (fps60.want_i >= 1)
		fps60.want_n = fps60.want_i;
	return SVC_ANSWER;   /* SKIP_N not written */
}

SVC_HOOK_CODE(h_226edc, "\tmovw\tr1, #0x6ad4\n\tmovt\tr1, #9\n");
svc_hook h_226edc = {
	.addr = 0x226edc, .nreloc = 8, .name = "mvc2:setSkipN", .before = net_skip_before,
	.entry = h_226edc_entry, .tramp_fn = h_226edc_tramp, .nolock = 1,
};

/* quartz.c: the CADisplayLink is about to send -drawView: */
void uikit_display_link_will_fire(double now_ms)
{
	(void)now_ms;
	if (!fps60.interval && !find_view())
		return;
	if (!fps60.on && !fps60.full)
		return;
	volatile int32_t *n = word_at(SKIP_N);
	if (*fps60.interval != fps60.set_i)
		fps60.want_i = *fps60.interval;
	if (*n != fps60.set_n)
		fps60.want_n = *n;
	uint32_t f = gles_frames_presented();
	int32_t drawn = (int32_t)(f - fps60.presented);
	fps60.presented = f;
	int fixed = *word_at(SKIP_FIXED) != 0;
	int32_t per_draw = fixed ? fps60.want_n : fps60.want_i;   /* the game's PS2 frames per frame drawn */
	if (fps60.full && per_draw < fps60.want_i)
		per_draw = fps60.want_i;                                /* 60 PS2 frames a second */
	if (*word_at(PS2_RUNNING) == 1 && fps60.want_i >= 1 && per_draw >= 1 && per_draw <= fps60.want_i) {
		if (fps60.on) {
			/* per_draw frames drawn every want_i vertical blanks (or matchspeed
			 * a second in matches), one PS2 frame each; credit in 1/60 frame */
			int32_t rate = fixed && fps60.speed ? fps60.speed : per_draw * 60 / fps60.want_i;
			fps60.credit += rate - drawn * 60;
			if (fps60.credit < -120)
				fps60.credit = -120;
			if (fps60.credit > 120)
				fps60.credit = 120;
			fps60.set_i = 1;
			fps60.set_n = fixed ? 1 : fps60.want_n;
			if (fps60.credit < 60)
				*fps60.prev_time = ios_cfabsolute_time();   /* not this time */
		} else {
			fps60.set_i = fps60.want_i;
			fps60.set_n = fixed ? per_draw : fps60.want_n;
		}
	} else {
		fps60.set_i = fps60.want_i;
		fps60.set_n = fps60.want_n;
		fps60.credit = 0;
	}
	if (*fps60.interval != fps60.set_i)
		*fps60.interval = fps60.set_i;
	if (*n != fps60.set_n)
		*n = fps60.set_n;
}

void mvc2_install(void)
{
	apply_patches();
	mvc2_perf_install();
	mvc2_stage_install();
	mvc2_gs_install();
	mvc2_tex_install();
	fps60.on = svc_switch_file("60fps");
	if (fps60.on) {
		tlog("mvc2: 60fps on");
		if (!svc_code_matches(0x226edc, "46f6d421c0f2090179440860") || svc_hook_install(&h_226edc) != 0)
			tlog("mvc2: FUN_00226edc mismatch: online versus game N");
	}
	fps60.full = svc_switch_file("fullspeed");
	fps60.speed = fps60.on ? svc_option_int("matchspeed", 0) : 0;
	if (fps60.speed && (fps60.speed < 30 || fps60.speed > 60)) {
		tlog("mvc2: matchspeed=%d not in 30-60: ignored", (int)fps60.speed);
		fps60.speed = 0;
	}
	if (fps60.speed)
		tlog("mvc2: matchspeed=%d", (int)fps60.speed);
	else if (fps60.full)
		tlog("mvc2: fullspeed on");
	match_frame_install();
	gamespeed_install();
	logo_install();
	mvc2_input_install();
	mvc2_menu_install();
	mvc2_lobby_install();
	gamekit_install();
	mvc2_unlock_install();
	mvc2_cheats_install();
}
