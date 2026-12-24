/* Entry point: memory budget, VitaRender init, .ipa unpack, Mach-O load, and launch. */
#include <psp2/appmgr.h>
#include <psp2/apputil.h>
#include <psp2/common_dialog.h>
#include <psp2/message_dialog.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/vshbridge.h>
#include <kubridge.h>

#include <stdarg.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <vitarender.h>
#include <vren_gl.h>

#include "font.h"
#include "fs/vfs.h"
#include "gfx.h"
#include "imports.h"
#include "input.h"
#include "ipa.h"
#include "log.h"
#include "macho.h"
#include "objc.h"
#include "services/services.h"
#include "sys/hle_lock.h"

void libsystem_init(void);
void threads_init(void);
void libstdcxx_init(void);
void fastpath_install(void);   /* sys/fastpath.c */
extern int uikit_main_reached;

/*
 * MAIN memory (365 MiB with ATTRIBUTE2=12):
 *   image        182 MiB  kubridge blocks at LOAD_BASE, taken before VitaRender:
 *                         __TEXT 2.6 MiB, __DATA 179 MiB (175 MiB of it the
 *                         PS2 code's zero-filled static work areas: its game
 *                         heap, the emulated GS VRAM and the GL command lists)
 *   newlib heap   64 MiB  shared by the game and the host (22 MiB at most in
 *                         use through boot, menus and a match in Vita3K)
 *   main stack     8 MiB  the UIKit thread; the game's pthreads take 2 and
 *                         3 MiB more (sys/threads.c)
 *   VitaRender        rest    minus VREN_RAM_THRESHOLD
 */
unsigned int _newlib_heap_size_user = 64 * 1024 * 1024;
unsigned int sceLibcHeapSize = 4 * 1024 * 1024;
const unsigned int sceUserMainThreadStackSize = 8 * 1024 * 1024;
/* one step above the game's pthreads and OpenAL's NSThread (sys/threads.c):
 * the main thread runs on core 2 next to that NSThread, and its -drawView:
 * should not wait for it at a vertical blank */
const int sceUserMainThreadPriority = 0x5F;

#define VREN_RAM_RESERVE (16 * 1024 * 1024)
#define GAME_TITLE "Marvel vs. Capcom 2"

static char bundle_dir[256];
static int gl_ready, fonts_ok;

static int file_exists(const char *path)
{
	SceIoStat st;
	return sceIoGetstat(path, &st) >= 0;
}

/* ---- message screen (as vita/src/main.c's fatal_error) ------------------ */

#define MSG_LINES 24
#define MSG_TEXT 12.0f
#define MSG_WIDTH 440.0f

static int wrap_lines(const char *msg, char lines[MSG_LINES][128])
{
	int n = 0;
	const char *p = msg;
	while (*p && n < MSG_LINES) {
		const char *end = strchr(p, '\n');
		if (!end)
			end = p + strlen(p);
		if (end == p)
			lines[n++][0] = 0;
		while (p < end && n < MSG_LINES) {
			const char *fit = NULL, *r = p;
			while (r < end) {
				const char *w = r;
				while (w < end && *w != ' ')
					w++;
				int len = (int)(w - p) < 127 ? (int)(w - p) : 127;
				memcpy(lines[n], p, len);
				lines[n][len] = 0;
				if (fit && font_width(lines[n], MSG_TEXT * 1.2f) > MSG_WIDTH)
					break;
				fit = w;
				r = w < end ? w + 1 : w;
			}
			int len = (int)(fit - p) < 127 ? (int)(fit - p) : 127;
			memcpy(lines[n], p, len);
			lines[n++][len] = 0;
			p = fit;
			while (p < end && *p == ' ')
				p++;
		}
		p = *end ? end + 1 : end;
	}
	return n;
}

/* Sony's shader compiler, which VitaRender needs to draw anything but a clear. */
static int shader_compiler_present(void)
{
	return file_exists("ur0:data/libshacccg.suprx") || file_exists("ur0:data/external/libshacccg.suprx");
}

static void vren_init_mvc2(int show_splash)
{
	if (gl_ready)
		return;
	VrenConfig cfg;
	vrenDefaultConfig(&cfg);
	cfg.width                  = SCREEN_W;
	cfg.height                 = SCREEN_H;
	cfg.display_buffers        = 3;
	cfg.msaa                   = VREN_MSAA_NONE;
	cfg.wait_vblank            = true;
	cfg.ram_reserve_bytes      = VREN_RAM_RESERVE;
	cfg.cdram_reserve_bytes    = 8u << 20;
	cfg.scratch_size_per_frame = 4u << 20;
	cfg.fbo_scenes_per_frame   = 8;
	cfg.show_splash            = show_splash != 0;
	cfg.enable_overlay         = true;
	cfg.theme_color_rgb        = 0x1E90FFu;
	cfg.enable_shader_cache    = true;
	cfg.fbo_msaa               = true;
	cfg.enable_auto_batch      = true;
	cfg.log_path               = "";
	if (!vrenInit(&cfg))
		tlog("vren: vrenInit failed");
	else
		tlog("vren: ready (VRAM %u KiB, RAM %u KiB)",
		     (unsigned)(vrenMemTotal(VREN_MEM_VRAM) >> 10),
		     (unsigned)(vrenMemTotal(VREN_MEM_RAM) >> 10));
	gl_ready = 1;
}

/* The message in the system's message dialog: it needs no shader compiler. */
static void dialog_and_quit(const char *title, const char *msg) __attribute__((noreturn));
static void dialog_and_quit(const char *title, const char *msg)
{
	static char text[1024];
	snprintf(text, sizeof(text), "%.100s\n\n%.900s", title, msg);
	vren_init_mvc2(0);
	SceMsgDialogUserMessageParam user;
	memset(&user, 0, sizeof(user));
	user.buttonType = SCE_MSG_DIALOG_BUTTON_TYPE_OK;
	user.msg = (SceChar8 *)text;
	SceMsgDialogParam param;
	sceMsgDialogParamInit(&param);
	param.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
	param.userMsgParam = &user;
	if (sceMsgDialogInit(&param) >= 0) {
		while (sceMsgDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) {
			glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
			glClear(GL_COLOR_BUFFER_BIT);
			vrenSwapBuffersEx(true, true);
		}
		sceMsgDialogTerm();
	}
	sceKernelExitProcess(0);
	for (;;)
		;
}

/* Show `msg` until a button or a touch, then quit. Our own text, because
 * Vita3K does not draw the system message dialog; but without the shader
 * compiler, the system dialog. */
static void show_and_quit(const char *title, const char *fmt, ...) __attribute__((noreturn, format(printf, 2, 3)));
static void show_and_quit(const char *title, const char *fmt, ...)
{
	char msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	log_sync();
	tlog("== %s: %s", title, msg);
	if (!shader_compiler_present())
		dialog_and_quit(title, msg);
	if (!gl_ready) {
		vren_init_mvc2(0);
		gfx_init();
	}
	if (!fonts_ok)
		fonts_ok = font_init() == 0;
	input_init();
	static char lines[MSG_LINES][128];
	int n = fonts_ok ? wrap_lines(msg, lines) : 0, armed = 0;
	input_state in;
	for (;;) {
		input_poll(&in);
		if (!in.held && !in.ntouch)
			armed = 1;
		else if (armed && (in.pressed || in.down))
			break;
		gfx_begin();
		gfx_rect(36, 30, 461, 260, 0x101420ffu);
		gfx_frame(36, 30, 461, 260, 1, 0x3a6cc8ffu);
		if (fonts_ok) {
			font_draw(title, 46, 40, 16, 0x39c6ffffu, ALIGN_LEFT, 0);
			for (int i = 0; i < n; i++)
				font_draw(lines[i], 46, 66 + i * 15.0f, MSG_TEXT * 1.2f, 0xffffffffu, ALIGN_LEFT, MSG_WIDTH);
			font_draw("Press any button or touch the screen to quit.", 46, 268, 11, 0x999999ffu, ALIGN_LEFT, MSG_WIDTH);
		}
		gfx_present();
	}
	sceKernelExitProcess(0);
	for (;;)
		;
}

/* ---- first start from an .ipa: the unpacking screen ------------------------- */

/* VitaRender once. One black frame goes to the display at once before any
 * offscreen framebuffer is bound. */
static void gl_up(void)
{
	if (!gl_ready) {
		vren_init_mvc2(1);
		gfx_init();
		gfx_begin();
		gfx_present();
	}
	if (!fonts_ok)
		fonts_ok = font_init() == 0;
}

static void unpack_progress(const char *name, uint64_t done, uint64_t total)
{
	static SceUInt64 last;
	SceUInt64 now = sceKernelGetProcessTimeWide();
	if (name && now - last < 100000)
		return;
	last = now;
	gl_up();
	float frac = total ? (float)done / (float)total : 1.0f;
	char pct[64];
	snprintf(pct, sizeof(pct), "%d%%  (%u of %u MB)", (int)(frac * 100.0f), (unsigned)(done >> 20), (unsigned)(total >> 20));
	gfx_begin();
	gfx_rect(36, 30, 461, 260, 0x101420ffu);
	gfx_frame(36, 30, 461, 260, 1, 0x3a6cc8ffu);
	if (fonts_ok) {
		font_draw(GAME_TITLE, 46, 40, 16, 0x39c6ffffu, ALIGN_LEFT, 0);
		font_draw("Unpacking the game from your .ipa.", 46, 80, MSG_TEXT * 1.2f, 0xffffffffu, ALIGN_LEFT, MSG_WIDTH);
		font_draw("This happens only on the first start.", 46, 98, MSG_TEXT * 1.2f, 0xffffffffu, ALIGN_LEFT, MSG_WIDTH);
		font_draw(name ? name : "", 46, 150, MSG_TEXT, 0x999999ffu, ALIGN_LEFT, MSG_WIDTH);
		font_draw(pct, 46, 200, MSG_TEXT * 1.2f, 0xffffffffu, ALIGN_LEFT, MSG_WIDTH);
	}
	gfx_rect(46, 170, 441, 14, 0x303848ffu);
	gfx_rect(46, 170, 441 * frac, 14, 0x3a6cc8ffu);
	gfx_present();
}

/* The unpacking screen started VitaRender, which keeps all main memory but
 * VREN_RAM_THRESHOLD, so the image's kubridge blocks no longer fit (a PS Vita,
 * 2026-10-30: "kuKernelAllocMemBlock __DATA failed (0x80024302)"; Vita3K does
 * not run out). The port starts again, with the game unpacked and VitaRender not
 * up yet; frames go on until the system ends this process. */
static void restart_after_unpack(void) __attribute__((noreturn));
static void restart_after_unpack(void)
{
	tlog("ipa: unpacked; restart");
	int r = sceAppMgrLoadExec("app0:eboot.bin", NULL, NULL);
	if (r == 0)
		for (int i = 0; i < 300; i++)
			unpack_progress(NULL, 1, 1);
	show_and_quit(GAME_TITLE ": the game is unpacked", "Start the game again. (sceAppMgrLoadExec: 0x%08X)", (unsigned)r);
}

/* ---- crashes: registers and the game's return addresses on the stack ---- */

static void on_abort(KuKernelAbortContext *ctx)
{
	char a[96], b[96];
	log_sync();   /* the report goes straight to the file: the process ends after it */
	tlog("!! %s abort at pc %08x (%s), lr %08x (%s)", ctx->abortType == 1 ? "data" : "prefetch",
	     (unsigned)ctx->pc, macho_describe(ctx->pc, a, sizeof(a)), (unsigned)ctx->lr, macho_describe(ctx->lr, b, sizeof(b)));
	tlog("   FAR %08x FSR %08x sp %08x", (unsigned)ctx->FAR, (unsigned)ctx->FSR, (unsigned)ctx->sp);
	tlog("   r0 %08x r1 %08x r2 %08x r3 %08x r4 %08x r5 %08x r6 %08x", (unsigned)ctx->r0, (unsigned)ctx->r1,
	     (unsigned)ctx->r2, (unsigned)ctx->r3, (unsigned)ctx->r4, (unsigned)ctx->r5, (unsigned)ctx->r6);
	tlog("   r7 %08x r8 %08x r9 %08x r10 %08x r11 %08x r12 %08x", (unsigned)ctx->r7, (unsigned)ctx->r8,
	     (unsigned)ctx->r9, (unsigned)ctx->r10, (unsigned)ctx->r11, (unsigned)ctx->r12);
	const uint32_t *sp = (const uint32_t *)ctx->sp;
	int shown = 0;
	for (int i = 0; i < 256 && shown < 16; i++) {
		uint32_t v = sp[i];
		if (v >= g_image.text_start && v < g_image.text_end) {
			tlog("   [sp+%03x] %s", i * 4, macho_describe(v, a, sizeof(a)));
			shown++;
		}
	}
	import_report();
	sceKernelExitProcess(1);
}

/* kubridge's abort handlers came with v0.3. With an older kubridge the module
 * loader leaves that import unresolved ("Library function entry not found ...
 * (ignored)") and a call jumps to address 0 (a real Vita's crash dump,
 * 2026-10-30). A resolved stub has the same instructions as the one of
 * kuKernelFlushCaches, which every kubridge has; only their immediates differ
 * (on a Vita and in Vita3K alike). */
static int ku_stub_resolved(const void *stub)
{
	const uint32_t *s = (const uint32_t *)((uintptr_t)stub & ~1u);
	const uint32_t *ref = (const uint32_t *)((uintptr_t)kuKernelFlushCaches & ~1u);
	return (s[0] & 0xfff0f000u) == (ref[0] & 0xfff0f000u) && (s[1] & 0xfff0f000u) == (ref[1] & 0xfff0f000u);
}

/* ---- requirements -------------------------------------------------------- */

static void check_requirements(void)
{
	int search_unk[2] = { 0, 0 };
	int no_kubridge = _vshKernelSearchModuleByName("kubridge", search_unk) < 0;
	if (!shader_compiler_present())   /* both at once when both are missing */
		show_and_quit(GAME_TITLE ": libshacccg.suprx is missing",
		              "ur0:data/libshacccg.suprx (Sony's shader compiler) is missing. Extract it with ShaRKBR33D or "
		              "ShaRKF00D and start the game again.%s",
		              no_kubridge ? "\n\nkubridge is missing too: install kubridge.skprx (v0.3.1 or later) under "
		                            "*KERNEL in ur0:tai/config.txt and reboot." : "");
	if (no_kubridge)
		show_and_quit(GAME_TITLE ": kubridge is missing",
		              "Install kubridge.skprx (v0.3.1 or later) under *KERNEL in ur0:tai/config.txt and reboot.");
	static const char *const candidates[] = {
		DATA_DIR "/" BUNDLE_NAME, DATA_DIR "/Payload/" BUNDLE_NAME,
		"ur0:data/mvc2/" BUNDLE_NAME, "ur0:data/mvc2/Payload/" BUNDLE_NAME,
	};
	char path[300];
	for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
		snprintf(path, sizeof(path), "%s/" APP_EXECUTABLE, candidates[i]);
		if (file_exists(path)) {
			snprintf(bundle_dir, sizeof(bundle_dir), "%s", candidates[i]);
			break;
		}
	}
	if (!bundle_dir[0]) {
		char err[256];
		int r = ipa_unpack(DATA_DIR "/" BUNDLE_NAME, unpack_progress, err, sizeof(err));
		if (r < 0)
			show_and_quit(GAME_TITLE ": cannot unpack the .ipa", "%s", err);
		if (r > 0 && gl_ready)
			restart_after_unpack();
		if (r > 0)
			snprintf(bundle_dir, sizeof(bundle_dir), "%s", DATA_DIR "/" BUNDLE_NAME);
	}
	if (!bundle_dir[0])
		show_and_quit(GAME_TITLE ": game files not found",
		              "Copy the .ipa of your Marvel vs. Capcom 2 (iOS 1.00.00) to " DATA_DIR "/ (any file "
		              "name ending in .ipa). It is unpacked there on the first start.\n\nOr copy its Payload/" BUNDLE_NAME
		              " folder to " DATA_DIR "/" BUNDLE_NAME ".");
	snprintf(path, sizeof(path), "%s/Info.plist", bundle_dir);
	tlog("bundle: %s (Info.plist %s)", bundle_dir, file_exists(path) ? "found" : "MISSING");
}

/* ---- the game ------------------------------------------------------------ */

static const char *argv_[] = { IOS_EXECUTABLE, NULL };
static const char *envp_[] = { "HOME=" IOS_HOME, NULL };
static const char *apple_[] = { "executable_path=" IOS_EXECUTABLE, NULL };
static int argc_ = 1;
static const char **argvp = argv_, **envpp = envp_;
static const char *progname = APP_EXECUTABLE;
/* struct ProgramVars, the 5th argument of a Mach-O initializer */
static struct { const void *mh; int *argc; const char ***argv; const char ***environ; const char **progname; } progvars;

int main(void)
{
	log_init();
	tlog(GAME_TITLE " Vita: start (built " __DATE__ " " __TIME__ ")");
	hle_lock_init();
	threads_init();
	/* core 0 is the PS2 game's alone (sys/threads.c): the main thread (it
	 * presents and draws the iOS text, about 1% of a core in a match) and
	 * VitaRender's garbage collector go to core 2 */
	int ar = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_2);
	if (ar < 0)
		tlog("main thread: core 2 refused (0x%08x)", (unsigned)ar);

	SceAppUtilInitParam init_param;
	SceAppUtilBootParam boot_param;
	memset(&init_param, 0, sizeof(init_param));
	memset(&boot_param, 0, sizeof(boot_param));
	sceAppUtilInit(&init_param, &boot_param);
	scePowerSetArmClockFrequency(444);
	scePowerSetBusClockFrequency(222);
	scePowerSetGpuClockFrequency(222);
	scePowerSetGpuXbarClockFrequency(166);

	check_requirements();

	if (ku_stub_resolved((const void *)kuKernelRegisterAbortHandler)) {
		KuKernelAbortHandlerOpt aopt = { .size = sizeof(aopt) };
		int ar = kuKernelRegisterAbortHandler(on_abort, NULL, &aopt);
		tlog("abort handler: %s (0x%08x)", ar < 0 ? "not available" : "on", (unsigned)ar);
	} else {
		const uint32_t *s = (const uint32_t *)((uintptr_t)kuKernelRegisterAbortHandler & ~1u);
		tlog("abort handler: not available (kubridge < v0.3; stub %08x %08x %08x)",
		     (unsigned)s[0], (unsigned)s[1], (unsigned)s[2]);
	}

	imports_init();
	libsystem_init();
	libstdcxx_init();
	vfs_init(bundle_dir, DATA_DIR "/home");
	objc_init();   /* the HLE classes exist before the binds that point at them */
	fastpath_install();   /* memcpy, memset and the guest mutexes without the bridge */
	char err[256], path[300];
	snprintf(path, sizeof(path), "%s/" APP_EXECUTABLE, bundle_dir);
	macho_image img;
	if (macho_load(path, &img, err, sizeof(err)) < 0)
		show_and_quit(GAME_TITLE ": cannot load " APP_EXECUTABLE, "%s", err);
	objc_load_image();
	/* VitaRender once, after the image's kubridge blocks: the game's EAGL renders
	 * with it, and the setup menu, the alert overlay and the message screens
	 * draw with gfx/font. The setup menu (services/mvc2_setup.c) comes before
	 * the hooks, which read the options it may change. */
	gl_up();
	if (mvc2_setup_run(bundle_dir))
		svc_conf_reload();
	services_image_loaded();   /* game-code hooks (services/mvc2.c) */

	progvars.mh = (const void *)img.text_start;
	progvars.argc = &argc_;
	progvars.argv = &argvp;
	progvars.environ = &envpp;
	progvars.progname = &progname;
	char where[96];
	for (int i = 0; i < img.ninit; i++) {
		uintptr_t fn = img.init_funcs[i];
		tlog("init %d/%d: %s", i + 1, img.ninit, macho_describe(fn, where, sizeof(where)));
		GUEST_CALL(fn, (uint32_t)argc_, (uint32_t)(uintptr_t)argv_, (uint32_t)(uintptr_t)envp_, (uint32_t)(uintptr_t)apple_,
		           (uint32_t)(uintptr_t)&progvars);
	}
	tlog("static initializers done; calling main");
	int ret = (int)GUEST_CALL(img.main_addr, (uint32_t)argc_, (uint32_t)(uintptr_t)argv_, (uint32_t)(uintptr_t)envp_,
	                          (uint32_t)(uintptr_t)apple_);
	tlog("main returned %d", ret);
	import_report();

	show_and_quit(GAME_TITLE ": the game stopped",
	              "The game was loaded and main() returned %d.\n"
	              "UIApplicationMain: %s.\n\n"
	              "%d relocations, %d binds (%d unresolved), %d C++ initializers.\n"
	              "Missing system functions the game called: %d.\n\n"
	              "Details are in " DATA_DIR "/log.txt.",
	              ret, uikit_main_reached ? "reached" : "NOT reached", img.rebases,
	              img.binds + img.lazy_binds + img.weak_binds, img.unresolved, img.ninit, import_missing_called());
}
