/* Native command-list replay, semaphore frame handshake, and fast 4/8-bit texture conversion. */
#include <psp2/kernel/threadmgr.h>

#include <malloc.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gl/gles.h"
#include "imports.h"
#include "log.h"
#include "macho.h"
#include "services.h"

int ios_pthread_mutex_lock(uint32_t *m);
int ios_pthread_mutex_unlock(uint32_t *m);

#define HS_MUTEX 0x2bd830         /* guards HS_WORD */
#define HS_WORD 0x366fa18         /* 2 go (pthread 1 to the PS2 thread), 1 done (back) */
#define QUIT_FLAG 0x2d69b0        /* FUN_0021f208 sleeps 1 s instead of yielding while it is set */
#define LR_WAIT_GO 0x22105c       /* FUN_00221038's call of FUN_0021f208: the PS2 thread waits for go */
#define LR_WAIT_DONE 0x226c02     /* FUN_00226bc4's: pthread 1 waits for done */
#define LR_FRAME_END 0x229f82     /* FUN_00229f0c's write of 1: the PS2 thread drew a frame */
#define LR_FRAME_END_BT 0x20e336  /* FUN_0020e25c's (the Bluetooth versus loop) */
#define WAIT_US 2000

#define LR_REPLAY_START 0x21fe00  /* FUN_0021fd48's call of FUN_002217f4, right before the replay loop */
#define LR_REPLAY_END 0x21fe58    /* its call of FUN_0022183c, right after it */
#define LR_STEP 0x22ca7c          /* FUN_0022ca24's call of FUN_0021fd48 (the other is pthread 1's exit path) */
#define LIST_MUTEX 0x2bd864       /* the command lists' mutex */
#define LIST_READY 0x36afa31      /* a byte per list: replayed, to present */
#define LIST_IDX 0x36afa38        /* the list being recorded */
#define LIST_COUNT 0x36afa3c      /* words in each list */
#define LIST_BASE 0x366fa24       /* the two lists, 0x8000 words each */
#define CMD_TABLE 0x2d181c        /* the replay's {size in words, handler} per command */
#define PS2_RUNNING 0x2d69bc      /* the PS2 game thread runs */
#define PS2_ENDED 0x2d69ac        /* it ended (FUN_00226bc4's abort) */
#define PS2_STATE 0x2d6ad0        /* paused in states 1, 2, 4, 5, 6 (FUN_0022807c) */
#define TERMINATING 0x2d69a0      /* applicationWillTerminate: no more handshakes */
#define GS_VRAM 0x3cfc400         /* the emulated GS memory, 16 MiB */
#define GS_VRAM_SIZE 0x1000000
#define VERT_POOLS 0x3cf2cf0      /* the GS vertex pools' state */
#define VERT_SPRITES 0x3cf2cfc    /* its cursors, in vertices (65,536 each) */
#define VERT_STRIPS 0x3cf2d00
#define VERT_HALF 0x8000
#define TEX_POOLS 0xb542400       /* +0x18 small (512 slots), +0x14 medium (1,024), +0x10 large (128), +0x24 malloc'ed (64) */
#define TEX_SIZES 0x295a30        /* texture sizes by TW / TH */
#define CLIENT_CACHE 0x366d774    /* the draw handlers' client state bytes (vertex, color, texcoord: 4 apart) */

static SceUID sem_go, sem_done;
static int handshake_on, overlap_on, replay_on;

static volatile uint32_t *word(uint32_t link)
{
	return (volatile uint32_t *)(uintptr_t)svc_rt(link);
}

static int cur_list(void)
{
	return *(volatile int32_t *)(uintptr_t)svc_rt(LIST_IDX) & 1;
}

/* FUN_0022807c: the PS2 game is paused (pthread 1 then gives no go) */
static int ps2_paused(void)
{
	uint32_t s = *word(PS2_STATE);
	return s == 1 || s == 2 || s == 4 || s == 5 || s == 6;
}

/* ---- the handshake ---------------------------------------------------------------- */

/* FUN_0021f990's write, and a wake-up for the thread that waits for it */
static void hs_set(uint32_t v)
{
	uint32_t *m = (uint32_t *)(uintptr_t)svc_rt(HS_MUTEX);
	ios_pthread_mutex_lock(m);
	*word(HS_WORD) = v;
	ios_pthread_mutex_unlock(m);
	if (v != 2)
		sceKernelSignalSema(sem_done, 1);
	if (v != 1)
		sceKernelSignalSema(sem_go, 1);
}

/* FUN_0021f9bc: the word, read under its mutex (which orders it after the
 * writer's records, as the original) */
static uint32_t hs_get(void)
{
	uint32_t *m = (uint32_t *)(uintptr_t)svc_rt(HS_MUTEX);
	ios_pthread_mutex_lock(m);
	uint32_t v = *word(HS_WORD);
	ios_pthread_mutex_unlock(m);
	return v;
}

/* FUN_0021f990(v) */
static int hs_write(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	hs_set(r->r[0]);
	r->r[0] = 0;   /* the original returns pthread_mutex_unlock's 0 */
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* FUN_0021f208: from the two polls, a wait for the other thread's write */
static int hs_yield(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	if (*word(QUIT_FLAG))
		return SVC_RUN;
	uint32_t lr = r->lr | 1;
	int go = lr == (svc_rt(LR_WAIT_GO) | 1);
	if (!go && lr != (svc_rt(LR_WAIT_DONE) | 1))
		return SVC_RUN;
	SceUInt timeout = WAIT_US;
	sceKernelWaitSema(go ? sem_go : sem_done, 1, &timeout);   /* no HLE lock held: a nolock hook */
	r->r[0] = 0;   /* sched_yield's result */
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* The trampolines re-execute each function's first bytes (none PC-relative). */
#define P_PUSH8 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush.w\t{r8, r10, r11}\n"
#define P_PUSH8B "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush.w\t{r8, r10}\n"
#define P_STR8 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tstr\tr8, [sp, #-4]!\n"
SVC_HOOK_CODE(h_21f990, "\tpush\t{r4, r5, r7, lr}\n\tmovw\tr4, #0xde8e\n\tadd\tr7, sp, #8\n");
SVC_HOOK_CODE(h_21f208, "\tpush\t{r7, lr}\n\tmovw\tr0, #0x7798\n\tmov\tr7, sp\n");

#define HOOK(var, link, n, label, b, a, nl) \
	svc_hook var = { .addr = link, .nreloc = n, .name = label, .before = b, .after = a, \
	                 .entry = var##_entry, .tramp_fn = var##_tramp, .nolock = nl }
HOOK(h_21f990, 0x21f990, 8, "perf:handshakeWrite", hs_write, NULL, 1);
HOOK(h_21f208, 0x21f208, 8, "perf:handshakeYield", hs_yield, NULL, 1);

/* ---- the overlap: copies of what a list reads ------------------------------------- */

/* Per list (idx & 1), filled while it is recorded and read while it is
 * replayed; reset when it is switched to again (replay_start). */
#define ARENA_SIZE (512 * 1024)
static uint8_t *arena[2];
static uint32_t arena_used[2];
static uint32_t rt_pools_lo, rt_pools_hi, rt_slots_lo, rt_slots_hi;   /* rec27's filter, at runtime addresses */
static volatile uint8_t list_unsafe[2];   /* a copy failed while the list recorded: no early go for it */
static volatile int overlap_stopped;      /* a vertex half overflowed: no early go from then on */

static void *arena_copy(const void *src, uint32_t n)
{
	int l = cur_list();
	uint32_t off = __atomic_fetch_add(&arena_used[l], (n + 7) & ~7u, __ATOMIC_RELAXED);
	if (off + n > ARENA_SIZE) {
		list_unsafe[l] = 1;
		static int told;
		if (!told++)
			tlog("perf: list copies over %u KiB: no early go", ARENA_SIZE >> 10);
		return NULL;
	}
	memcpy(arena[l] + off, src, n);
	return arena[l] + off;
}

/* The pointer in r0 of a recorder: n records of `stride` bytes, copied. */
static void copy_r0(svc_regs *r, uint32_t n, uint32_t max, uint32_t stride)
{
	if (!overlap_on || n == 0 || n > max || r->r[0] < 0x10000)
		return;
	void *q = arena_copy((const void *)(uintptr_t)r->r[0], n * stride);
	if (q)
		r->r[0] = (uint32_t)(uintptr_t)q;
}

/* FUN_00220d64(p, n): cmd 0x25, 16-byte records (the overlay at 0x366d790,
 * rewritten every PS2 frame by FUN_00219020) */
static int rec25(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	copy_r0(r, r->r[1], 256, 16);
	return SVC_RUN;
}

/* FUN_00220b54(p, n): cmd 0x22, 8-byte records (the stick at 0x366e7ac; the
 * fade quad 0x2bd998 and the __TEXT tables do not change under a replay) */
static int rec22(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t p = r->r[0];
	if (p == svc_rt(0x2bd998) || (p >= g_image.text_start && p < g_image.text_end))
		return SVC_RUN;
	copy_r0(r, r->r[1], 64, 8);
	return SVC_RUN;
}

/* FUN_00220ce0(p, n): cmd 0x26, 20-byte records (the final quad at 0x36b2c90) */
static int rec26(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	copy_r0(r, r->r[1], 64, 20);
	return SVC_RUN;
}

/* FUN_00220de8(p, n): cmd 0x27, 24-byte records. The GS pools have halves
 * per list and the 0xb549d80 slots are rewritten with the same values; the
 * rest (TileDraw objects' vertices) is copied. About 1,450 calls a frame. */
static int rec27(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t p = r->r[0];
	if ((p >= rt_pools_lo && p < rt_pools_hi) || (p >= rt_slots_lo && p < rt_slots_hi))
		return SVC_RUN;
	copy_r0(r, r->r[1], 64, 24);
	return SVC_RUN;
}

/* FUN_00220f7c(obj, x, y, color, string, flags): cmd 0x31, text. The string
 * (the 5th argument, on the caller's stack) is copied. */
static int rec31(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t *stack = (uint32_t *)(r + 1);
	const char *s = (const char *)(uintptr_t)stack[0];
	if (!overlap_on || (uintptr_t)s < 0x10000)
		return SVC_RUN;
	uint32_t len = strnlen(s, 4096);
	char *q = arena_copy(s, len + 1);
	if (q) {
		q[len] = 0;
		stack[0] = (uint32_t)(uintptr_t)q;
	}
	return SVC_RUN;
}

/* ---- the overlap: halves of the GS vertex pools and the texture pools ----------- */

/* A frame using more of a half than this stops the early go (the busiest
 * frames seen use about 13,000 strip vertices); the pools have no bound
 * check, and an odd list's strips past its half overwrite the cursors. */
#define VERT_SAFE 0x6000
static volatile uint32_t vert_base;   /* the PS2 thread's: the half its cursors started from */
static volatile int serial_since_stop; /* a go given after a replay since the stop: whole pools again */

static void vert_stop(uint32_t us, uint32_t ut)
{
	if (overlap_stopped)
		return;
	overlap_stopped = 1;
	tlog("perf: GS vertices %u + %u (list %u): overlap off", (unsigned)us, (unsigned)ut,
	     VERT_HALF);
}

/* FUN_0022ad48, at the start of every PS2 frame: the cursors to the start of
 * the recording list's half (it was replayed before this list was switched
 * to). Once the overlap stopped and a go came after a whole replay, both
 * lists use the whole pools again. */
static int verts_reset(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	volatile uint32_t *sp = word(VERT_SPRITES), *st = word(VERT_STRIPS);
	uint32_t us = *sp - vert_base, ut = *st - vert_base;
	if (us > VERT_SAFE || ut > VERT_SAFE)
		vert_stop(us, ut);
	vert_base = overlap_stopped && serial_since_stop ? 0 : cur_list() ? VERT_HALF : 0;
	*sp = vert_base;
	*st = vert_base;
	r->r[0] = svc_rt(VERT_POOLS);
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* FUN_00241768 / FUN_002412d8 / FUN_00241114: the texture cache's copies
 * (converted and paletted textures) come from three pools of slots and, past
 * them, malloc'ed blocks the game frees at each frame drawn. Here each list
 * has half of each pool and its own malloc'ed blocks (host calloc). */
static const uint32_t pool_base[3] = { 0x4d02400, 0x5502400, 0x9502400 };
static const uint32_t pool_size[3] = { 0x4000, 0x10000, 0x40000 };
static const uint32_t pool_per[3] = { 0x100, 0x200, 0x40 };   /* slots per half */
#define POOL_OVF 64
static struct {
	uint32_t n[3], novf;
	void *ovf[POOL_OVF];
} PH[2];
static int alloc_half;   /* the PS2 thread's: the half since its last reset */

static uint32_t pool_take(uint32_t bits)
{
	int c = bits <= 0x20007 ? 0 : bits <= 0x80007 ? 1 : bits <= 0x200007 ? 2 : 3;
	typeof(PH[0]) *ph = &PH[alloc_half];
	if (c < 3 && ph->n[c] < pool_per[c])
		return svc_rt(pool_base[c]) + (alloc_half * pool_per[c] + ph->n[c]++) * pool_size[c];
	static int told;
	if (ph->novf >= POOL_OVF) {
		if (!(told & 1))
			tlog("perf: texture copies: no room (class %d, %u bits)", c, (unsigned)bits);
		told |= 1;
		return 0;
	}
	void *m = calloc(1, c < 3 ? pool_size[c] : bits >> 3);
	if (m)
		ph->ovf[ph->novf++] = m;
	if (!(told & 2) && c < 3)
		tlog("perf: texture copies: pool %d full, malloc'ed", c);
	told |= c < 3 ? 2 : 0;
	return (uint32_t)(uintptr_t)m;
}

/* FUN_00241768(tex0): a copy buffer for the texture, sized as the original */
static int pool_get(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	const uint32_t *t = (const uint32_t *)(uintptr_t)r->r[0];
	uint32_t lo = t[0], hi = t[1], psm = (lo >> 20) & 0x3f, res = 0;
	if (psm <= 0x14 && ((1u << psm) & 0x180005)) {
		const uint32_t *tab = (const uint32_t *)(uintptr_t)svc_rt(TEX_SIZES);
		uint32_t w = tab[(lo >> 26) & 0xf], ht = tab[((lo >> 30) | (hi << 2)) & 0xf];
		uint32_t bpp = psm == 0 ? 32 : psm == 2 ? 16 : psm == 0x13 ? 8 : 4;
		res = pool_take(w * ht * bpp);
	}
	r->r[0] = res;
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* FUN_002412d8, after the go of a frame drawn: the recording list's half
 * is free again (its last replay ended before the switch) */
static int pool_reset(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	int half = cur_list();
	typeof(PH[0]) *ph = &PH[half];
	for (uint32_t i = 0; i < ph->novf; i++)
		free(ph->ovf[i]);
	memset(ph, 0, sizeof(*ph));
	alloc_half = half;
	r->r[0] = 0;
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* FUN_00220398(pixels, w, h, format): the cache made a texture. A 32-bit
 * texture's pixels are read straight from GS memory at the replay: copied. */
static int tex_new(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t p = r->r[0], w = r->r[1], ht = r->r[2];
	int vram = p - svc_rt(GS_VRAM) < GS_VRAM_SIZE;
	if (overlap_on && vram && r->r[3] == 0 && w - 1 < 1024 && ht - 1 < 1024) {
		uint32_t bytes = w * ht * 4, q = pool_take(bytes * 8);
		if (q) {
			memcpy((void *)(uintptr_t)q, (const void *)(uintptr_t)p, bytes);
			r->r[0] = q;
		} else {
			list_unsafe[cur_list()] = 1;
		}
	}
	return SVC_RUN;
}

/* ---- the overlap: the replay without the list mutex, and the early go ---------- */

static int replay_open, early_go;   /* pthread 1's */

/* FUN_002217f4 from FUN_0021fd48 (pthread 1, lr 0x21fe00): the list switch
 * is done (idx is the list to record next), the replay of the other starts.
 * With the overlap: the closed list is hidden from the present, the list
 * mutex let go, and go given now. */
static int replay_start(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	if ((r->lr | 1) != (svc_rt(LR_REPLAY_START) | 1))
		return SVC_RUN;
	const uint32_t *frame = (const uint32_t *)(r + 1);   /* FUN_0021fd48's: [0] the mutex, [8] its lr */
	if (!overlap_on || frame[0] != svc_rt(LIST_MUTEX))
		return SVC_RUN;
	int b = cur_list(), a = b ^ 1;
	arena_used[b] = 0;
	list_unsafe[b] = 0;
	/* the PS2 thread waits for go: its cursors hold the closed list's last frame */
	uint32_t vb = vert_base, us = *word(VERT_SPRITES) - vb, ut = *word(VERT_STRIPS) - vb;
	if (us > VERT_SAFE || ut > VERT_SAFE)
		vert_stop(us, ut);
	*(volatile uint8_t *)(uintptr_t)svc_rt(LIST_READY + a) = 0;   /* a byte: its neighbours are the recorders' */
	__sync_synchronize();
	replay_open = 1;
	ios_pthread_mutex_unlock((uint32_t *)(uintptr_t)svc_rt(LIST_MUTEX));
	if (!overlap_stopped && !list_unsafe[a] && frame[8] == (svc_rt(LR_STEP) | 1) &&
	    !*word(TERMINATING) && *word(PS2_RUNNING) && !ps2_paused()) {
		hs_set(2);
		early_go = 1;
	} else if (overlap_stopped) {
		serial_since_stop = 1;   /* this pass's go comes after the replay */
	}
	return SVC_RUN;
}

/* FUN_0022183c from FUN_0021fd48 (lr 0x21fe58): the replay ended; the list
 * mutex again (FUN_0021fd48 lets it go next), and the list to present */
static int replay_end(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	if ((r->lr | 1) != (svc_rt(LR_REPLAY_END) | 1) || !replay_open)
		return SVC_RUN;
	ios_pthread_mutex_lock((uint32_t *)(uintptr_t)svc_rt(LIST_MUTEX));
	int a = cur_list() ^ 1;
	*(volatile uint8_t *)(uintptr_t)svc_rt(LIST_READY + a) = 1;
	replay_open = 0;
	return SVC_RUN;
}

/* FUN_00226bc4 (pthread 1, after its replay): go, unless given early, then
 * wait for done. After an early go it always waits, whatever the pause state
 * says now, so pthread 1's own records stay after the PS2 frame. */
static int go_and_wait(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	r->r[0] = 0;
	r->r[1] = 0;
	int given = early_go;
	early_go = 0;
	if (!given) {
		if (!*word(PS2_RUNNING) || ps2_paused())
			return SVC_ANSWER;
		hs_set(2);
	}
	if (hs_get() == 1)
		return SVC_ANSWER;
	for (;;) {
		if (*word(PS2_ENDED))
			break;
		if (*word(QUIT_FLAG)) {
			sceKernelDelayThread(1000000);   /* FUN_0021f208's sleep(1) */
		} else {
			SceUInt timeout = WAIT_US;
			sceKernelWaitSema(sem_done, 1, &timeout);
		}
		if (hs_get() == 1)
			break;
	}
	return SVC_ANSWER;
}

/* FUN_0021fcbc (main thread, -drawView:): is the replayed list ready? The
 * original only tries the list mutex and skips the vertical blank when a
 * recorder holds it, which the PS2 thread now does throughout the replay. */
static int ready_test(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t *m = (uint32_t *)(uintptr_t)svc_rt(LIST_MUTEX);
	ios_pthread_mutex_lock(m);
	int i = *(volatile int32_t *)(uintptr_t)svc_rt(LIST_IDX);
	uint32_t j = i > 0 ? 0 : (uint32_t)(i + 1);
	uint32_t v = *(volatile uint8_t *)(uintptr_t)svc_rt(LIST_READY + j) & 1;
	ios_pthread_mutex_unlock(m);
	r->r[0] = v;
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* ---- the texture conversion natively (2026-11-03) ------------------------------------
 * FUN_00241324(tex0) turns an 8-bit (PSMT8) or 4-bit (PSMT4) texture of GS
 * memory and its 32-bit CLUT into RGBA in a copy buffer of FUN_00241768. */
#define CONV_IDX 0xb502400
#define CONV_CLUT 0xb542728
#define VRAM_BASE 0x36b2c5c   /* FUN_0022a1a4: the TBP that GS memory's copy starts at */

static uint32_t fn_241768;

static uint32_t conv_native(const uint32_t *tex0)
{
	uint32_t lo = tex0[0], hi = tex0[1], psm = (lo >> 20) & 0x3f;
	const uint32_t *tab = (const uint32_t *)(uintptr_t)svc_rt(TEX_SIZES);
	uint32_t w = tab[(lo >> 26) & 0xf], ht = tab[((lo >> 30) | (hi << 2)) & 0xf], n = w * ht;
	uint32_t key[2] = { (lo & 0xfc0fffff) | ((hi & 0x780000) << 1), hi };
	uint32_t dst = (uint32_t)GUEST_CALL(fn_241768, (uint32_t)(uintptr_t)key);
	if (!dst)
		return 0;
	uint32_t base = *(volatile uint32_t *)(uintptr_t)svc_rt(VRAM_BASE);
	const uint8_t *vram = (const uint8_t *)(uintptr_t)svc_rt(GS_VRAM);
	uint8_t *idx = (uint8_t *)(uintptr_t)svc_rt(CONV_IDX);
	uint32_t *pal = (uint32_t *)(uintptr_t)svc_rt(CONV_CLUT), *o = (uint32_t *)(uintptr_t)dst;
	uint32_t nc = psm == 0x13 ? 256 : 16;
	memcpy(idx, vram + ((lo & 0x3fff) - base) * 0x400, psm == 0x13 ? n : n / 2);
	if (psm == 0x14)
		for (uint32_t *q = (uint32_t *)idx, k = n / 8; k; k--, q++)
			*q = (*q & 0x0f0f0f0fu) << 4 | ((*q >> 4) & 0x0f0f0f0fu);
	memcpy(pal, vram + (((hi & 0x7ffff) >> 5) - base) * 0x400, nc * 4);
	if (psm == 0x13)
		for (uint32_t b = 0; b < 256; b += 32)
			for (uint32_t k = 8; k < 16; k++) {
				uint32_t t = pal[b + k];
				pal[b + k] = pal[b + k + 8];
				pal[b + k + 8] = t;
			}
	for (uint32_t k = 0; k < nc; k++) {
		uint32_t v = pal[k], a = v >> 24;
		a = v < 0x81000000u && !(a & 0x80) ? (v >> 23) & 0x1fe : 0xff;
		pal[k] = (v & 0xffffff) | a << 24;
	}
	if (psm == 0x13) {
		uint32_t i = 0;
		for (; i + 8 <= n; i += 8) {
			uint32_t a, b;
			memcpy(&a, idx + i, 4);
			memcpy(&b, idx + i + 4, 4);
			o[i] = pal[a & 0xff];
			o[i + 1] = pal[(a >> 8) & 0xff];
			o[i + 2] = pal[(a >> 16) & 0xff];
			o[i + 3] = pal[a >> 24];
			o[i + 4] = pal[b & 0xff];
			o[i + 5] = pal[(b >> 8) & 0xff];
			o[i + 6] = pal[(b >> 16) & 0xff];
			o[i + 7] = pal[b >> 24];
		}
		for (; i < n; i++)
			o[i] = pal[idx[i]];
	} else {
		/* the swapped bytes: an even pixel is the high nibble, an odd one the low */
		for (uint32_t i = 0; i + 1 < n; i += 2) {
			uint32_t b = idx[i >> 1];
			o[i] = pal[b >> 4];
			o[i + 1] = pal[b & 0xf];
		}
		if (n & 1)
			o[n - 1] = pal[idx[n >> 1] >> 4];
	}
	return dst;
}

/* what the native conversion takes; else the game's code */
static int conv_supported(const uint32_t *tex0)
{
	uint32_t lo = tex0[0], hi = tex0[1], psm = (lo >> 20) & 0x3f;
	if ((psm != 0x13 && psm != 0x14) || (hi & 0x780000))
		return 0;
	const uint32_t *tab = (const uint32_t *)(uintptr_t)svc_rt(TEX_SIZES);
	uint32_t n = tab[(lo >> 26) & 0xf] * tab[((lo >> 30) | (hi << 2)) & 0xf];
	return n && (psm == 0x13 ? n : n / 2) <= 0x40000;
}

static int conv_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	const uint32_t *tex0 = (const uint32_t *)(uintptr_t)r->r[0];
	if (!conv_supported(tex0))
		return SVC_RUN;
	r->r[0] = conv_native(tex0);
	r->r[1] = 0;
	return SVC_ANSWER;
}

SVC_HOOK_CODE(h_241324, P_PUSH8);
SVC_HOOK_CODE(h_220398, P_PUSH8);
SVC_HOOK_CODE(h_2412d8, P_STR8);
SVC_HOOK_CODE(h_241768, P_STR8);
SVC_HOOK_CODE(h_22ad48, "\tmovw\tr0, #0x7f9a\n\tmovs\tr1, #0\n\tmovt\tr0, #0x3ac\n");
SVC_HOOK_CODE(h_2217f4, "\tpush\t{r4, r7, lr}\n\tmovw\tr0, #0x8684\n\tadd\tr7, sp, #4\n");
SVC_HOOK_CODE(h_22183c, "\tmovw\tr1, #0x8644\n\tmovt\tr1, #7\n");
SVC_HOOK_CODE(h_226bc4, "\tpush\t{r4, r7, lr}\n\tmovw\tr0, #0xfde8\n\tadd\tr7, sp, #4\n");
SVC_HOOK_CODE(h_21fcbc, "\tpush\t{r4, r5, r7, lr}\n\tmovw\tr0, #0xdb94\n\tadd\tr7, sp, #8\n");
SVC_HOOK_CODE(h_220d64, P_PUSH8B);
SVC_HOOK_CODE(h_220b54, P_PUSH8B);
SVC_HOOK_CODE(h_220ce0, P_PUSH8B);
SVC_HOOK_CODE(h_220de8, P_PUSH8B);
SVC_HOOK_CODE(h_220f7c, P_PUSH8);

HOOK(h_241324, 0x241324, 8, "perf:texConvert", conv_before, NULL, 1);
HOOK(h_220398, 0x220398, 8, "overlap:texNew", tex_new, NULL, 1);
HOOK(h_2217f4, 0x2217f4, 8, "overlap:replayStart", replay_start, NULL, 0);
HOOK(h_22183c, 0x22183c, 8, "overlap:replayEnd", replay_end, NULL, 0);
HOOK(h_2412d8, 0x2412d8, 8, "overlap:texPools", pool_reset, NULL, 1);
HOOK(h_22ad48, 0x22ad48, 10, "overlap:vertexPools", verts_reset, NULL, 1);
HOOK(h_241768, 0x241768, 8, "overlap:texCopyGet", pool_get, NULL, 1);
HOOK(h_226bc4, 0x226bc4, 8, "overlap:goAndWait", go_and_wait, NULL, 1);
HOOK(h_21fcbc, 0x21fcbc, 8, "overlap:readyTest", ready_test, NULL, 1);
HOOK(h_220d64, 0x220d64, 8, "overlap:rec25", rec25, NULL, 1);
HOOK(h_220b54, 0x220b54, 8, "overlap:rec22", rec22, NULL, 1);
HOOK(h_220ce0, 0x220ce0, 8, "overlap:rec26", rec26, NULL, 1);
HOOK(h_220de8, 0x220de8, 8, "overlap:rec27", rec27, NULL, 1);
HOOK(h_220f7c, 0x220f7c, 8, "overlap:rec31", rec31, NULL, 1);

typedef struct {
	svc_hook *h;
	const char *sig;
	uint32_t at2;
	const char *sig2;
} hook_check;

/* in this order: what is harmless alone first, the replay's mutex and the
 * present test last (H2 before H1) */
static const hook_check overlap_hooks[] = {
	{ &h_220d64, "f0b503af2de9000582464cf6", 0x220dc8, "252241f8202030462af038ed" },
	{ &h_220b54, "f0b503af2de9000582464cf6", 0x220bb8, "222241f8202030462af040ee" },
	{ &h_220ce0, "f0b503af2de9000582464cf6", 0x220d44, "262241f8202030462af07aed" },
	{ &h_220de8, "f0b503af2de9000582464cf6", 0x220e4c, "272241f8202030462af0f6ec" },
	{ &h_220f7c, "f0b503af2de9000d84b00093", 0x220fd8, "312201eb800ad346caf80880" },
	{ &h_22ad48, "47f69a700021c0f2ac307844", 0, NULL },
	{ &h_241768, "f0b503af4df8048d02680024", 0, NULL },
	{ &h_2412d8, "f0b503af4df8048d41f21014", 0, NULL },
	{ &h_220398, "f0b503af2de9000d4df8040d", 0, NULL },
	{ &h_226bc4, "90b54ff6e85001afc0f20a00", 0, NULL },
	{ &h_22183c, "48f24461c0f207014ef2fe10", 0, NULL },
	{ &h_2217f4, "90b548f2846001afc0f20700", 0, NULL },
	{ &h_21fcbc, "b0b54df6943002afc0f20900", 0, NULL },
};

static int code_ok(const hook_check *c)
{
	return c->h->installed ||
	       (svc_code_matches(c->h->addr, c->sig) && (!c->sig2 || svc_code_matches(c->at2, c->sig2)));
}

static int install(const hook_check *c)
{
	return c->h->installed ? 0 : svc_hook_install(c->h);
}

static void overlap_install(void)
{
	for (unsigned i = 0; i < sizeof(overlap_hooks) / sizeof(overlap_hooks[0]); i++)
		if (!code_ok(&overlap_hooks[i])) {
			tlog("perf: %s mismatch: overlap off", overlap_hooks[i].h->name);
			return;
		}
	arena[0] = memalign(64, ARENA_SIZE);
	arena[1] = memalign(64, ARENA_SIZE);
	if (!arena[0] || !arena[1]) {
		tlog("perf: overlap copies alloc failed: overlap off");
		return;
	}
	for (unsigned i = 0; i < sizeof(overlap_hooks) / sizeof(overlap_hooks[0]); i++)
		if (install(&overlap_hooks[i]) != 0) {
			/* a hook in the list's order failed: the ones before it are safe alone */
			tlog("perf: %s hook failed: overlap off", overlap_hooks[i].h->name);
			return;
		}
	rt_pools_lo = svc_rt(0x39f2cf0);
	rt_pools_hi = svc_rt(VERT_POOLS);
	rt_slots_lo = svc_rt(0xb549d80);
	rt_slots_hi = svc_rt(0xb549ee0);
	overlap_on = 1;
	tlog("perf: overlap on");
}

/* ---- the native replay of the draw commands ---------------------- */

/* The replay calls a command's handler with r0 = the command's words; the
 * draw commands' entries in CMD_TABLE get this stub, which enters through the
 * import bridge (8-byte stack, the HLE lock, registers kept) */
uint64_t mvc2_replay_adapter(const uint32_t *w, uint32_t lr) __attribute__((used));
void mvc2_replay_entry(void);
__asm__("\t.pushsection .text.mvc2_replay, \"ax\", %progbits\n"
        "\t.syntax unified\n"
        "\t.arm\n"
        "\t.align 2\n"
        "\t.global mvc2_replay_entry\n"
        "\t.type mvc2_replay_entry, %function\n"
        "mvc2_replay_entry:\n"
        "\tldr\tr12, 1f\n"
        "\tb\timport_entry\n"
        "1:\t.word\tmvc2_replay_adapter\n"
        "\t.size mvc2_replay_entry, . - mvc2_replay_entry\n"
        "\t.popsection\n" SVC_ASM_MODE);

static uint32_t replay_orig[7];   /* the guest's handlers of 0x21-0x27 (Thumb) */

uint64_t mvc2_replay_adapter(const uint32_t *w, uint32_t lr)
{
	(void)lr;
	const uint32_t *cmd = (const uint32_t *)(uintptr_t)w[0];
	uint32_t c = cmd[0];
	if (!gles_replay_draw(c, cmd[1], (int)cmd[2], (volatile uint8_t *)(uintptr_t)svc_rt(CLIENT_CACHE)) &&
	    c - 0x21u < 7)
		GUEST_CALL(replay_orig[c - 0x21], w[0]);
	return 0;
}

static void replay_install(void)
{
	if (svc_switch_file("noreplay")) {
		tlog("perf: native replay off (noreplay)");
		return;
	}
	volatile uint32_t *tab = (volatile uint32_t *)(uintptr_t)svc_rt(CMD_TABLE);
	for (uint32_t c = 0x22; c <= 0x27; c++)
		if (tab[2 * c] != 3 || tab[2 * c + 1] != (svc_rt(0x21fb98 + 8 * (c - 0x22)) | 1)) {
			tlog("perf: replay table mismatch (cmd 0x%x): native replay off", (unsigned)c);
			return;
		}
	for (uint32_t c = 0x22; c <= 0x27; c++) {
		replay_orig[c - 0x21] = tab[2 * c + 1];
		tab[2 * c + 1] = (uint32_t)(uintptr_t)mvc2_replay_entry;
	}
	replay_on = 1;
	tlog("perf: native replay cmds 0x22-0x27");
}

/* ---- setup ---------------------------------------------------------------------- */

void mvc2_perf_install(void)
{
	if (svc_switch_file("nosema")) {
		tlog("perf: nosema: handshake sched_yield");
	} else if (!svc_code_matches(0x21f990, "b0b54df68e6402afc0f20904") ||
	           !svc_code_matches(0x21f208, "80b547f298706f46c0f20b00")) {
		tlog("perf: handshake code mismatch: sched_yield");
	} else {
		sem_go = sceKernelCreateSema("mvc2 go", 0, 0, 1, NULL);
		sem_done = sceKernelCreateSema("mvc2 done", 0, 0, 1, NULL);
		if (sem_go >= 0 && sem_done >= 0 && svc_hook_install(&h_21f990) == 0 && svc_hook_install(&h_21f208) == 0) {
			handshake_on = 1;
			tlog("perf: handshake sema");
		}
	}
	if (!handshake_on)
		tlog("perf: overlap off: no handshake sema");
	else if (svc_switch_file("nooverlap"))
		tlog("perf: nooverlap: overlap off");
	else
		overlap_install();
	replay_install();
	if (svc_switch_file("noconvfast"))
		tlog("perf: noconvfast: native conversion off");
	else if (!svc_code_matches(0x241324, "f0b503af2de9000d88b06c46") ||
	         !(h_241768.installed || svc_code_matches(0x241768, "f0b503af4df8048d02680024")))
		tlog("perf: FUN_00241324/FUN_00241768 mismatch: native conversion off");
	else {
		fn_241768 = svc_rt(0x241768) | 1;
		if (svc_hook_install(&h_241324) == 0)
			tlog("perf: native conversion 8/4-bit");
	}
}
