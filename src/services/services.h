/* Shared declarations for MVC2 service modules and native hooks. */
#ifndef SERVICES_H
#define SERVICES_H

#include <stdint.h>

#include "objc.h"

/* ---- setup once the image is loaded -------------------------------------- */

/* Puts the game's native hooks (mvc2.c) on the loaded image. Idempotent.
 * main.c calls it right after objc_load_image(). */
void services_image_loaded(void);

/* mvc2.c (called by services_image_loaded) */
void mvc2_install(void);
/* mvc2_input.c (called by mvc2_install): the Vita's buttons */
void mvc2_input_install(void);
/* 1 while a match is running (PS2_RUNNING == 1 && IN_MATCH != 0); safe before install */
int mvc2_in_match(void);
/* mvc2_input.c: the CUSTOM control type (controls=custom).
 * Each button or rear panel zone does a set of the six attacks and assists
 * in a match, kept in conf.ini as btn_<name>=lp+hk (none: nothing). */
enum {
	MVC2_BTN_SQUARE, MVC2_BTN_TRIANGLE, MVC2_BTN_CROSS, MVC2_BTN_CIRCLE,
	MVC2_BTN_L, MVC2_BTN_R, MVC2_BTN_REAR_L, MVC2_BTN_REAR_R, MVC2_NBTN
};
enum { MVC2_ACT_LP = 1, MVC2_ACT_HP = 2, MVC2_ACT_LK = 4, MVC2_ACT_HK = 8, MVC2_ACT_A1 = 16, MVC2_ACT_A2 = 32 };
extern const char *const mvc2_btn_key[MVC2_NBTN];   /* conf.ini's names */
extern const uint8_t mvc2_btn_default[MVC2_NBTN];   /* CLASSIC's buttons */
/* a conf.ini value ("lp+hk", "none") as MVC2_ACT_* bits; `def` when s is
 * NULL or names nothing known */
unsigned mvc2_action_parse(const char *s, unsigned def);
/* the bits as conf.ini's text, into buf */
const char *mvc2_action_conf(unsigned act, char *buf, unsigned n);
/* mvc2_menu.c (called by mvc2_install): the buttons in the menus */
void mvc2_menu_install(void);
/* mvc2_unlock.c (called by mvc2_install): the Secret Factor unlocked */
void mvc2_unlock_install(void);
/* mvc2_cheats.c (called by mvc2_install / FUN_00076e00): VitaRender overlay cheats */
void mvc2_cheats_install(void);
void mvc2_cheats_tick(void);
/* mvc2_perf.c (called by mvc2_install): the frame handshake on semaphores,
 * overlap, native draw replay and native texture conversion */
void mvc2_perf_install(void);
/* mvc2_stage.c (called by mvc2_install): the stage's vertex kernel natively */
void mvc2_stage_install(void);
/* mvc2_xform.c: FUN_00011634's vertex loop four vertices at a time, for
 * mvc2_stage.c's xform_fog; 0 when it leaves the mesh to xform_fog's loops */
int stage_xform4(const uint32_t *p, int flag_b);
int stage_xform4_107a0(const uint32_t *p);
int stage_xform4_6724(const uint32_t *p);
int stage_xform4_10538(const uint32_t *p);
/* mvc2_gs.c (called by mvc2_install): the GS emulation of the stage's strip
 * packets natively */
void mvc2_gs_install(void);
/* mvc2_stage.c: active stage index (0-16, or -1 if unavailable) and 3D stage
 * fog parameters for the current match frame (0 when disabled, out of match,
 * or off on this stage) */
int mvc2_stage_id(void);
int mvc2_stage_fog(float col[4], float *nearf, float *farf);
/* mvc2_gs.c, for gles.c's cmd 0x27: Q / Q0 of the n strip pool vertices at
 * ptr into w (and raw Q = depth into raw_q when non-NULL). Returns 2 when Q
 * varies across the strip (perspective needed), 1 when all vertices have a
 * valid uniform Q, or 0 when not a native stage strip */
int mvc2_gs_strip_w(uintptr_t ptr, int n, float *w, float *raw_q);
/* mvc2_tex.c (called by mvc2_install): FUN_0001b658's texture residency
 * check answered from a cache of list nodes */
void mvc2_tex_install(void);

/* ---- logging and switches (misc.c) ---------------------------------------- */

/* One log line per (prefix, key): "prefix: message". */
void svc_note(const char *prefix, const char *key, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/* A failing import's first call: "prefix: name -> value (not available in the port)". */
void svc_fail(const char *prefix, const char *name, int value);

/* Clear an out-pointer argument (CFErrorRef *, CFTypeRef *, ...) of `words` words. */
static inline void svc_clear_out(void *p, int words)
{
	uint32_t *w = p;
	for (int i = 0; w && i < words; i++)
		w[i] = 0;
}

/* An option: its value in DATA_DIR/conf.ini ("name=1" or "name=0") when
 * conf.ini names it; else 1 when the switch file DATA_DIR/<name> exists;
 * else 1 for "60fps", "fullspeed" and "widescreen", 0 for the rest.
 * env.platform options become files on the Vita: "no-unlock-all" turns the
 * unlock off (web: env.platform.unlockAll = false) and "no-auto-offline"
 * keeps the OFFLINE popup (web: env.platform.autoOffline = false). */
int svc_switch_file(const char *name);

/* A number from DATA_DIR/conf.ini ("name=40"), or `def` when it does not
 * name the option. */
int svc_option_int(const char *name, int def);

/* The value of an option in DATA_DIR/conf.ini as written ("gamespeed=normal"
 * gives "normal"), or NULL when it does not name it. */
const char *svc_option_text(const char *name);

/* conf.ini with keys[i] set to values[i] (each line naming one gets the
 * value; comments and the other options stay; a key without a line is added
 * at the end); 0, or -1 when it could not be written. The values read
 * above stay the old ones until svc_conf_reload, which reads conf.ini again. */
int svc_conf_set(const char *const *keys, const char *const *values, int n);
void svc_conf_reload(void);

/* The setup menu (mvc2_setup.c), before the game: shown when conf.ini's
 * setupmenu is not 0 or SELECT is held. 1 when it changed conf.ini. */
int mvc2_setup_run(const char *bundle_dir);
/* The setup menu's pieces, for the online lobby's screen (mvc2_setup.c):
 * the game's own pictures and fonts, in screen pixels. ui_open loads them
 * (0, or -1 when the game's files are missing); ui_close frees them. Fonts:
 * labels (capitals, digits), descriptions (no comma), the instructions'
 * 29 letters (mvc2_setup_fonts.h). Hint cells: 10 circle, 11 triangle,
 * 12 square, 13 cross. */
enum { UI_FONT_L, UI_FONT_D, UI_FONT_I };
enum { UI_LEFT, UI_CENTER, UI_RIGHT };
int ui_open(void);
void ui_close(void);
void ui_tick(void);
void ui_background(void);
void ui_badge(const char *l1, const char *l2);
void ui_instruction(const char *s);
void ui_description(const char *a, const char *b);
void ui_panel(float x, float y, float w, float h);
void ui_pill(float x, float y, float w, float h, int lit);
void ui_row(float x, float y, float w, float h, int lit, const char *label, uint32_t top, uint32_t bottom, const char *val,
            float scale);
float ui_text(int font, const char *s, float x, float y, float scale, uint32_t top, uint32_t bottom, int align);
float ui_text_width(int font, const char *s, float scale);
void ui_hint(float x, float y, int cell, uint32_t color, const char *what);

/* The online lobby (mvc2_lobby.c), opened by -[GKPeerPickerController show]
 * (gamekit.c) on the main thread. done(1, arg) once the other console is
 * linked, done(0, arg) when the player leaves; close: without done. */
void mvc2_lobby_open(void (*done)(int ok, void *arg), void *arg);
void mvc2_lobby_close(void);
void mvc2_lobby_install(void);   /* VS MODE: the lobby without the Bluetooth notice */
void gamekit_install(void);      /* the game's receive queue under one lock (gamekit.c) */

/* ---- Foundation values (misc.c) ---------------------------------------------
 * Messages to the Foundation module's classes (between modules,
 * messages). Results are autoreleased; 0 when the class or the selector is
 * missing. */
id svc_number_int(int v);                        /* NSNumber numberWithInt: */
id svc_number_ll(int64_t v);                     /* NSNumber numberWithLongLong: */
id svc_array(const id *objs, int n);             /* NSArray of objs */
/* The objects of an NSArray or NSSet: a malloc'ed array (free it) and their
 * number; NULL and 0 for nil or a non-collection. */
id *svc_items(id coll, int *count);
/* NSError domain/code with userInfo {NSLocalizedDescription: desc}; desc NULL: no userInfo. */
id svc_error(const char *domain, int code, const char *desc);

/* ---- hooks on the image's native functions (hook.c) -------------------------
 *
 * Installs a native hook on a guest ARM/Thumb function by
 * taking its block slot (m.hook). Here the code runs on the CPU, so a hooked
 * function's first instructions are replaced by `ldr.w pc, [pc, #0]` and the
 * address of a host stub (8 bytes; the function must start 4-byte aligned).
 * The stub saves r0-r3, r4 and lr, calls the C `before` handler, and either
 * answers at once (r0:r1 from the handler) or runs the original function
 * through a trampoline: the instructions the patch replaced, re-executed in
 * host code, and a jump back into the function after them. With an `after`
 * handler, lr is replaced by a host thunk that runs the handler when the
 * function returns, then returns to the real caller.
 *
 * SVC_HOOK_CODE emits the per-hook code (an ARM entry stub that loads the
 * hook into r12, and the Thumb trampoline). Its `relocated` instructions
 * must be the ones the patch covers (nreloc bytes, none PC-relative), as
 * the build's signature check guarantees.
 */

typedef struct svc_hook svc_hook;

/* The registers at the hooked function's entry, as the entry stub pushed
 * them (hook.c's svc_hook_entry): r4 is still the caller's r4, lr the return
 * address (runtime, Thumb bit set). A before handler may change r[0..3]: the
 * original function gets the changed arguments. */
typedef struct {
	uint32_t r4, r5, hook, lr;
	uint32_t r[4];
} svc_regs;

enum { SVC_RUN = 0, SVC_ANSWER = 1 };

/* SVC_ANSWER: return to the caller at once with r0:r1 = regs->r[0], r[1].
 * SVC_RUN: run the original function, then `after` when it is set; *user (0
 * on entry) is handed to `after`. */
typedef int (*svc_before_fn)(svc_hook *h, svc_regs *regs, uint32_t *user);
/* res[0], res[1]: the original function's r0:r1 (they may be changed). */
typedef void (*svc_after_fn)(svc_hook *h, uint32_t res[2], uint32_t user);

struct svc_hook {
	uint32_t resume;        /* +0, read by the trampoline: runtime address after the relocated code | 1 */
	uint32_t tramp;         /* +4, read by svc_hook_entry: the trampoline (Thumb) | 1 */
	uint32_t addr;          /* link address of the function (Thumb code, 4-byte aligned) */
	uint32_t nreloc;        /* bytes the trampoline re-executes (8 or 10) */
	const char *name;
	svc_before_fn before;
	svc_after_fn after;
	void (*entry)(void);    /* SVC_HOOK_CODE's ARM entry stub */
	void (*tramp_fn)(void); /* SVC_HOOK_CODE's trampoline */
	int installed;
	int nolock;             /* the handlers run without the HLE lock (they must be thread-safe) */
};

/* Runtime address of a link address of the image. */
uint32_t svc_rt(uint32_t link);
/* 1 when the 12 bytes at a link address of the image are `hex` (24 digits). */
int svc_code_matches(uint32_t link, const char *hex);
/* Patch the function's entry (after a signature check by the caller). 0 or -1. */
int svc_hook_install(svc_hook *h);
/* Call the original function of an installed hook, bypassing the hook. */
uint32_t svc_hook_call_original(svc_hook *h, const uint32_t *args, int n);

/* The assembler mode the C compiler is in, restored after each asm block. */
#ifdef __thumb__
#define SVC_ASM_MODE "\t.thumb\n"
#else
#define SVC_ASM_MODE "\t.arm\n"
#endif

/* Declares var##_entry / var##_tramp and emits their code. `var` is the
 * (global) svc_hook the code belongs to; define it with
 * .entry = var##_entry, .tramp_fn = var##_tramp. The jump back keeps every
 * register and the flags: it puts the resume address below sp and pops it. */
#define SVC_HOOK_CODE(var, relocated)                                           \
	void var##_entry(void);                                                 \
	void var##_tramp(void);                                                 \
	__asm__("\t.pushsection .text." #var ", \"ax\", %progbits\n"            \
	        "\t.syntax unified\n"                                           \
	        "\t.arm\n"                                                      \
	        "\t.align 2\n"                                                  \
	        "\t.global " #var "_entry\n"                                    \
	        "\t.type " #var "_entry, %function\n"                           \
	        #var "_entry:\n"                                                \
	        "\tldr\tr12, =" #var "\n"                                       \
	        "\tb\tsvc_hook_entry\n"                                         \
	        "\t.ltorg\n"                                                    \
	        "\t.size " #var "_entry, . - " #var "_entry\n"                  \
	        "\t.thumb\n"                                                    \
	        "\t.align 2\n"                                                  \
	        "\t.global " #var "_tramp\n"                                    \
	        "\t.type " #var "_tramp, %function\n"                           \
	        "\t.thumb_func\n"                                               \
	        #var "_tramp:\n"                                                \
	        relocated                                                       \
	        "\tsub\tsp, sp, #8\n"                                           \
	        "\tstr\tr0, [sp]\n"                                             \
	        "\tldr\tr0, =" #var "\n"                                        \
	        "\tldr\tr0, [r0]\n"                                             \
	        "\tstr\tr0, [sp, #4]\n"                                         \
	        "\tpop\t{r0, pc}\n"                                             \
	        "\t.ltorg\n"                                                    \
	        "\t.size " #var "_tramp, . - " #var "_tramp\n"                  \
	        "\t.popsection\n" SVC_ASM_MODE)

#endif
