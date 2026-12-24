/* Native PS2 GS strip packet emulation, texture clamp seam fix, and perspective UVs. */
#include <arm_neon.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "gl/gles.h"
#include "imports.h"
#include "log.h"
#include "services.h"

int ios_pthread_mutex_lock(uint32_t *m);
int ios_pthread_mutex_unlock(uint32_t *m);

#define GS_REGS_PTR 0x298238   /* -> ST, the GS register shadow (0x2eabac) */
#define GS_CTX 0x3cf2cf0       /* C: +0 IMAGE flag, +8 staged count, +0x10 strip cursor, +0x14/+0x18/+0x1c lists, +0x28 REGLIST table */
#define GS_STAGE 0x36b2cf0     /* SG: the staging vertices, 0x34 bytes each */
#define GS_STRIPS 0x3b72cf0    /* the strip pool, 65,536 vertices of 24 bytes; C right after it */
#define GS_GATE 0x36b2008      /* FUN_00226ebc's word: nonzero on a PS2 frame not drawn */
#define TEX_CACHE 0xb542400    /* FUN_00240bc0's cache: +4 the last hit, +8 the list */
#define LIST_MUTEX 0x2bd864    /* the command lists' mutex (not recursive) */
#define BIND_ON 0x36afa30      /* u8: FUN_00220670's dedupe (0x36afa31+ are the lists' ready bytes) */
#define BIND_LAST 0x36afa34
#define BIND_FLAG 0x2bd860
#define LIST_IDX 0x36afa38     /* the list being recorded */
#define LIST_COUNT 0x36afa3c   /* words in each list */
#define LIST_BASE 0x366fa24    /* the two lists, 0x8000 words each */
#define SG_SIZE 0x34
#define VTX 24
#define POOL_N 0x10000
#define MAX_N 4096             /* vertices a packet done natively (a bound on what is read, not the game's) */
#define CTX_BYTES 0xa8         /* C's header and its 16-entry REGLIST table */
#define ST_BYTES 0x190

/* ---- state ------------------------------------------------------------------------- */

static uint32_t rt_regs_ptr, rt_ctx, rt_stage, rt_pool, rt_gate, rt_cache, rt_mutex;
static uint32_t rt_bind_on, rt_bind_last, rt_bind_flag, rt_list_idx, rt_list_count, rt_list_base;
static uint32_t fn_240bc0;

/* why a packet runs the game's code */
enum { F_SHAPE, F_LISTS, F_TYPE, F_CLAMP3, F_SMALL, F_OVERFLOW, NFALL };

static inline uint32_t ld32(uint32_t a)
{
	return *(const volatile uint32_t *)(uintptr_t)a;
}

static inline float f32(uint32_t u)
{
	float f;
	memcpy(&f, &u, 4);
	return f;
}

static inline uint32_t u32(float f)
{
	uint32_t u;
	memcpy(&u, &f, 4);
	return u;
}

/* NEON's multiply (round to nearest, denormals flushed, the default NaN) and
 * its exact conversion of a small integer */
static inline float n_mul(float a, float b)
{
	return vget_lane_f32(vmul_f32(vdup_n_f32(a), vdup_n_f32(b)), 0);
}

static inline float n_f32(int32_t i)
{
	return vget_lane_f32(vcvt_f32_s32(vdup_n_s32(i)), 0);
}

/* ---- the packet --------------------------------------------------------------------- */

typedef struct {
	const uint32_t *g;          /* the GIF packet */
	const uint32_t *va, *vb;    /* tag 2's vertices, the clip tag's: 6 words each (rgba, Q, S, T, XYZ lo, hi) */
	uint32_t v, c, n;           /* tag 2's vertices, the clipped triangles, v + 3c */
	uint32_t nreg2, clip, end;  /* tag 2's NREG, a clip tag follows, the address after the last tag */
	uint32_t *st;               /* ST */
	uint32_t cx, cur;           /* the context (PRIM's or PRMODE's CTXT), the strip cursor */
	uint32_t cl_lo, cl_hi, tx_lo, tx_hi, wms, wmt;   /* CLAMP_cx, TEX0_cx, the wrap modes */
} gs_pkt;

/* The shape and the state FUN_0022ad5c's native version needs; F_* when the
 * game's code must run. Only what the game itself would read is read. */
static int gs_select(const uint32_t *g, gs_pkt *p)
{
	/* tag 1: NLOOP 1, no EOP, REGLIST, NREG 3: PRIM, TEX0_1, CLAMP_1 (the
	 * pad after its three registers is not read) */
	if (g[0] != 1 || g[1] != 0x34000000 || g[2] != 0x860 || g[3] != 0)
		return F_SHAPE;
	/* tag 2: RGBAQ, ST, XYZ2, one vertex a loop (NREG 3) or three (NREG 9) */
	const uint32_t *t2 = g + 12;
	uint32_t lo = t2[0], tri;
	if (lo & 0xffff0000u)
		return F_SHAPE;
	if (t2[1] == 0x34000000 && t2[2] == 0x521 && t2[3] == 0) {
		p->nreg2 = 3;
		tri = 1;
	} else if (t2[1] == 0x94000000 && t2[2] == 0x21521521 && t2[3] == 5) {
		p->nreg2 = 9;
		tri = 3;
	} else {
		return F_SHAPE;
	}
	uint32_t v = (lo & 0x7fff) * tri, c = 0;
	if (v > MAX_N)
		return F_SHAPE;
	/* 24 bytes a vertex; NREG * NLOOP odd (v odd): a pad of 8 bytes */
	const uint32_t *q = t2 + 4 + 6 * v + (v & 1 ? 2 : 0);
	p->va = t2 + 4;
	p->vb = q + 4;
	p->clip = !(lo & 0x8000);
	if (p->clip) {
		/* the clipped triangles: EOP, REGLIST, NREG 9, (1, 2, d) (1, 2, 5) (1, 2, 5) */
		if ((q[0] & 0xffff8000u) != 0x8000 || q[1] != 0x94000000 || q[2] != 0x21521d21 || q[3] != 5)
			return F_SHAPE;
		c = q[0] & 0x7fff;
		if (v + 3 * c > MAX_N)
			return F_SHAPE;
		q += 4 + 18 * c + (c & 1 ? 2 : 0);
	}
	p->g = g;
	p->v = v;
	p->c = c;
	p->n = v + 3 * c;
	p->end = (uint32_t)(uintptr_t)q;

	/* nothing staged and the three lists empty (always so after an EOP) */
	const uint32_t *ctx = (const uint32_t *)(uintptr_t)rt_ctx;
	if (ctx[2] | ctx[5] | ctx[6] | ctx[7])
		return F_LISTS;
	/* FUN_0022a68c's strips: PRIM type 3 or 4, and FST 0 (ST, not UV) */
	uint32_t prim = g[4], type = prim & 7;
	if ((type != 3 && type != 4) || (prim & 0x100))
		return F_TYPE;
	uint32_t *st = (uint32_t *)(uintptr_t)ld32(rt_regs_ptr);
	uint32_t attr = (st[0xa8 / 4] & 1) ? prim : st[0xa0 / 4];   /* PRMODECONT: PRIM's or PRMODE's attributes */
	uint32_t cx = (attr >> 9) & 1;
	p->st = st;
	p->cx = cx;
	p->cl_lo = cx ? st[0x18 / 4] : g[8];
	p->cl_hi = cx ? st[0x1c / 4] : g[9];
	p->tx_lo = cx ? st[0xf8 / 4] : g[6];
	p->tx_hi = cx ? st[0xfc / 4] : g[7];
	p->wms = p->cl_lo & 3;
	p->wmt = (p->cl_lo >> 2) & 3;
	if (p->wms == 3 || p->wmt == 3)   /* FUN_0022bf40 would print per vertex */
		return F_CLAMP3;
	if (p->n == 1 || p->n == 2)       /* FUN_0022a68c's path for n <= 2 (FUN_00023370 can send them) */
		return F_SMALL;
	/* The game has no bound: past the pool's end it would write into C
	 * itself, re-reading the cursor at every vertex. */
	p->cur = ctx[4];
	if (p->cur > POOL_N || p->n > POOL_N - p->cur)
		return F_OVERFLOW;
	return -1;
}

/* ---- the vertices -------------------------------------------------------------------- */

/* S / Q and T / Q by VFP's vdiv, as FUN_0022bf40's (0x22bf6a, 0x22bf6e), on
 * {S, T} in a NEON register: the quotients come back in it, for NEON to store
 * and test. (C's `/` would leave them in two s registers, and GCC would put
 * them together through the ARM registers.) */
static inline float32x2_t vfp_div2(float32x2_t st, float q)
{
	register float32x2_t d asm("d1") = st;
	__asm__("vdiv.f32 s2, s2, %1\n\tvdiv.f32 s3, s3, %1" : "+w"(d) : "t"(q));
	return d;
}

static uint8_t gs_flags[MAX_N + 8] __attribute__((aligned(8)));   /* a vertex's UV may need the clamp */

/* emit's parts: a vertex's x, y, z and rgba; its s and t and their flag;
 * the divides for its s and t */
static inline void emit_xyz(const uint32_t *src, uint32_t *o, int32x2_t off, int32x2_t sh, uint32x2_t m16)
{
	uint32x2_t xz = vld1_u32(src + 4);
	uint32x2_t xy = vand_u32(vshl_u32(vdup_lane_u32(xz, 0), sh), m16);   /* lo & 0xffff, lo >> 16 */
	vst1_f32((float *)o, vcvt_n_f32_s32(vsub_s32(vreinterpret_s32_u32(xy), off), 4));
	vst1_lane_f32((float *)o + 2, vcvt_f32_s32(vreinterpret_s32_u32(xz)), 1);
	o[3] = src[0];
}

static inline void emit_uv(float32x2_t uv, uint32_t *o, uint8_t *fl, uint32x2_t wm, uint32x2_t k_min, uint32x2_t k_span)
{
	vst1_f32((float *)o + 4, uv);
	uint32x2_t f = vand_u32(vcge_u32(vsub_u32(vreinterpret_u32_f32(uv), k_min), k_span), wm);
	vst1_lane_u8(fl, vreinterpret_u8_u32(vpmax_u32(f, f)), 0);
}

static inline float32x2_t emit_div(const uint32_t *src)
{
	return vfp_div2(vld1_f32((const float *)(src + 2)), ((const float *)src)[1]);   /* Q by vldr */
}

/* FUN_0022ba74 and FUN_0022a68c's loop for n vertices of src (rgba, Q, S, T,
 * XYZ lo, hi) into the pool at o:
 *   x, y  FUN_0022ba74 converts (lo >> 4) & 0xfff and lo >> 20 with NEON's
 *         vcvt, adds 0.5, 0.25, 0.125, 0.0625 for the four fraction bits
 *         and subtracts XYOFFSET's integer part (vcvt.f32.s32 of
 *         (OFX >> 4) & 0xfff), all NEON. Every step is exact (17 significant
 *         bits at most), so x = ((lo & 0xffff) - (OFX & 0xfff0)) / 16, made
 *         here as an integer and converted once from fixed point with 4
 *         fraction bits; a zero is +0.0 both ways.
 *   z     FUN_0022a68c's NEON vcvt.f32.s32 of XYZ's high word (0x22a70e),
 *         round to nearest.
 *   rgba  RGBAQ's low word.
 *   s, t  S / Q and T / Q, VFP (FST 0: FUN_0022bf40's first two lines).
 * The coordinate whose wrap mode is 1 or 2 and whose quotient is not a
 * positive normal below 1 (the only values FUN_0022bf40 leaves as they are
 * whatever FPSCR.FZ says) gets its flag byte set, for clamp_pass. */
static void emit(const uint32_t *restrict src, uint32_t *restrict o, uint32_t n, int32x2_t off, uint32x2_t wm,
                 uint8_t *restrict fl)
{
	static const int32_t sh_l[2] = { 0, -16 };
	const int32x2_t sh = vld1_s32(sh_l);
	const uint32x2_t m16 = vdup_n_u32(0xffff), k_min = vdup_n_u32(0x00800000), k_span = vdup_n_u32(0x3f000000);
	if (n) {
		/* A vertex's divides are issued an iteration ahead, so that the
		 * next vertex's x, y, z come between them and their quotients'
		 * stores (the VFP divider is not pipelined). */
		float32x2_t uv = emit_div(src);
		uint32_t k = 0;
		for (; k + 1 < n; k++, src += 6, o += 6) {
			__builtin_prefetch(src + 6 * 6);
			emit_xyz(src, o, off, sh, m16);
			emit_uv(uv, o, fl + k, wm, k_min, k_span);
			uv = emit_div(src + 6);
		}
		emit_xyz(src, o, off, sh, m16);
		emit_uv(uv, o, fl + k, wm, k_min, k_span);
	}
	memset(fl + n, 0, 4);
}

/* ---- perspective (2026-11-03) -------------------------------------------------------
 * FUN_0022bf40 divides S and T by Q per vertex, so GL interpolates the
 * quotients across a triangle in screen space: the stages' big floor
 * triangles look stretched and bent (the iOS version's look). The GS
 * interpolates S, T and Q and divides per pixel. So for each pool vertex the
 * native parse keeps Q and a hash of the vertex's six words (a vertex the
 * game's code wrote later in that slot does not match), and gles.c draws a
 * strip whose vertices all have their Q with the position (x, y, z) * w and
 * w = Q / Q0, Q0 the strip's first Q: the iOS transform (FUN_00011634) sends
 * Q = W, the depth, where the PS2 sent 1 / W, so the GPU's perspective-correct
 * interpolation of S / Q over w gives what the PS2's GS drew.
 * Off with noperspective. */
typedef struct {
	float q;
	uint32_t hash;
} pool_q_entry;

static pool_q_entry *pool_q;   /* POOL_N entries, by pool index */

static inline uint32_t vtx_hash(const uint32_t *v)
{
	uint32_t h = 0x811c9dc5u;   /* FNV-1a over the six words */
	for (int i = 0; i < 6; i++)
		h = (h ^ v[i]) * 0x01000193u;
	return h;
}

/* the Q of n vertices of src (rgba, Q, S, T, XYZ lo, hi) written at pool index i */
static void keep_q(const uint32_t *src, const uint32_t *o, uint32_t i, uint32_t n)
{
	for (uint32_t k = 0; k < n; k++, src += 6, o += 6) {
		pool_q[i + k].q = f32(src[1]);
		pool_q[i + k].hash = vtx_hash(o);
	}
}

int mvc2_gs_strip_w(uintptr_t ptr, int n, float *w, float *raw_q)
{
	if (!pool_q || n <= 0 || ptr < rt_pool || (ptr - rt_pool) % VTX)
		return 0;
	uint32_t i = (uint32_t)(ptr - rt_pool) / VTX;
	if (i >= POOL_N || (uint32_t)n > POOL_N - i)
		return 0;
	const uint32_t *v = (const uint32_t *)ptr;
	int any = 0;
	float q0 = 0;
	for (int k = 0; k < n; k++, v += 6) {
		const pool_q_entry *e = &pool_q[i + k];
		float q = e->q;
		if (e->hash != vtx_hash(v) || !(q > 1e-30f && q < 1e30f))
			return 0;   /* one vertex without its Q: the strip as the game draws it */
		if (!k)
			q0 = q;
		w[k] = q / q0;   /* the strip's Q grows with the depth: w is Q, kept near 1 */
		if (raw_q)
			raw_q[k] = q;
		any |= q != q0;
	}
	return any ? 2 : 1;
}

static int clampfix_on;   /* CLAMP_TO_EDGE + half-texel REGION_CLAMP when linear; off with noclampfix/gscheck */

/* FUN_0022bf40 for one coordinate: *o its quotient as stored, mode its wrap
 * mode (1 CLAMP, 2 REGION_CLAMP), src the source S or T and q the source Q,
 * e the texture's TW or TH, mn and mx the region's MINU and MAXU (or MINV
 * and MAXV). The compares (vcmpe) and divides are VFP, the products NEON
 * (0x22bffc, 0x22c038), as the game's. When half_texel is set (linear
 * filtering with clampfix_on), endpoints are inset by 0.5 texel so bilinear
 * filtering never bleeds across wrap or atlas-region seams. */
static void __attribute__((noinline)) clamp_coord(uint32_t *o, uint32_t mode, uint32_t src, uint32_t q, uint32_t e,
                                                  uint32_t mn, uint32_t mx, int half_texel)
{
	float x = f32(*o);
	float W = f32((127u + e) << 23);   /* 1 << e, exactly as its vcvt */
	/* REGION_CLAMP, only for x < 0 or x > 1 (ordered: NaN goes on) */
	if (mode == 2 && (x < 0.0f || x > 1.0f)) {
		float Q = f32(q);
		float fmn = n_f32((int32_t)mn), fmx = n_f32((int32_t)mx);
		float y = n_mul(W, f32(src)) / Q;
		if (half_texel && W >= 2.0f) {
			float hi = fmx + 0.5f;
			if (hi > W - 0.5f)
				hi = W - 0.5f;
			float lo = fmn + 0.5f;
			if (lo > hi)
				lo = hi;
			if (lo > y)
				y = lo;
			if (hi < y)
				y = hi;
		} else {
			if (fmn > y)
				y = fmn;   /* __floatundisf(MINU): the same value */
			if (fmx < y)
				y = fmx;
		}
		y = n_mul(y, Q) / W / Q;
		*o = u32(y);
		x = y;
	}
	if (half_texel && W >= 2.0f) {
		float eps = 0.5f / W;
		if (x <= eps)
			*o = u32(eps);
		else if (x >= 1.0f - eps)
			*o = u32(1.0f - eps);
		return;
	}
	/* then CLAMP's test (vcmpe; bhi, then vcmpe 1.0; ge: NaN stores nothing) */
	if (x <= 0.0f)
		*o = 0x358637bd;
	else if (x >= 1.0f)
		*o = 0x3f7fffef;
}

static void clamp_vertex(uint32_t *o, const uint32_t *src, const gs_pkt *p, int half_texel)
{
	uint32_t cl = p->cl_lo, clh = p->cl_hi;
	if (p->wms)
		clamp_coord(o + 4, p->wms, src[2], src[1], (p->tx_lo >> 26) & 0xf, (cl >> 4) & 0x3ff, (cl >> 14) & 0x3ff,
		            half_texel);
	if (p->wmt)
		clamp_coord(o + 5, p->wmt, src[3], src[1], ((p->tx_lo >> 30) | (p->tx_hi << 2)) & 0xf,
		            ((cl >> 24) | (clh << 8)) & 0x3ff, (clh >> 2) & 0x3ff, half_texel);
}

/* the flagged vertices of emit's n, four flags at a time */
static uint32_t clamp_pass(const uint32_t *src, uint32_t *o, uint32_t n, const gs_pkt *p, int half_texel)
{
	uint32_t slow = 0;
	for (uint32_t k = 0; k < n; k += 4) {
		uint32_t w;
		memcpy(&w, gs_flags + k, 4);
		if (!w)
			continue;
		for (uint32_t j = k; j < k + 4 && j < n; j++)
			if (gs_flags[j]) {
				clamp_vertex(o + 6 * j, src + 6 * j, p, half_texel);
				slow++;
			}
	}
	return slow;
}

/* ---- the commands --------------------------------------------------------------------- */

/* FUN_00240bc0's test of a cache entry against TEX0 (0x240be4-0x240c2c) */
static inline int tex_match(const volatile uint32_t *e, uint32_t lo, uint32_t hi)
{
	uint32_t x = lo ^ e[3], psm = (lo >> 20) & 0x3f;
	if ((x & 0xfffff) || ((e[3] >> 20) & 0x3f) != psm)
		return 0;
	uint32_t y = hi ^ e[4];
	if ((x & 0xfc000000) | (y & 3))
		return 0;
	return psm - 0x13 > 1 || !(y & 0x7fffe0);
}

/* FUN_00240bc0's hits: the last hit, then the list (the first match becomes
 * the last hit; a dry run leaves it). 1 and *tex when the match has its
 * texture (e[5]); 0 when the game's code must run: no match, or a match
 * without a texture, which the game makes at once, without looking on. */
static int tex_lookup(uint32_t lo, uint32_t hi, uint32_t *tex, int dry)
{
	volatile uint32_t *cache = (volatile uint32_t *)(uintptr_t)rt_cache;
	const volatile uint32_t *e = (const volatile uint32_t *)(uintptr_t)cache[1];
	if (e && e[0] && tex_match(e, lo, hi))
		return (*tex = e[5]) != 0;
	for (const volatile uint32_t *link = cache + 2; (e = (const volatile uint32_t *)(uintptr_t)*link) != NULL;
	     link = e + 7) {
		if (!e[0] || !tex_match(e, lo, hi))
			continue;
		if (!dry)
			cache[1] = (uint32_t)(uintptr_t)e;
		return (*tex = e[5]) != 0;
	}
	return 0;
}

/* FUN_00220670(tex), cmd 0x17: 1 recorded, 0 deduped or the list full */
static int bind(uint32_t tex)
{
	volatile uint8_t *on = (volatile uint8_t *)(uintptr_t)rt_bind_on;
	volatile uint32_t *last = (volatile uint32_t *)(uintptr_t)rt_bind_last, *flag = (volatile uint32_t *)(uintptr_t)rt_bind_flag;
	if (*on == 1 && *last == tex && *flag == 0xffffffffu)
		return 0;
	uint32_t *m = (uint32_t *)(uintptr_t)rt_mutex;
	ios_pthread_mutex_lock(m);
	uint32_t idx = ld32(rt_list_idx);
	volatile uint32_t *count = (volatile uint32_t *)(uintptr_t)(rt_list_count + 4 * idx);
	uint32_t c = *count;
	if (0x8000u - c <= 1) {
		ios_pthread_mutex_unlock(m);
		return 0;
	}
	*count = c + 2;
	volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)(rt_list_base + (idx << 17) + 4 * c);
	w[1] = 0;
	w[0] = 0x17;
	ios_pthread_mutex_unlock(m);
	w[1] = tex;
	*on = 1;   /* a byte, as the game's strb */
	*last = tex;
	*flag = 0xffffffffu;
	return 1;
}

/* FUN_00220de8(ptr, n), cmd 0x27. (mvc2_perf.c's hook on it lets the pool's
 * pointers through unchanged.) */
static void rec27(uint32_t ptr, uint32_t n)
{
	uint32_t *m = (uint32_t *)(uintptr_t)rt_mutex;
	ios_pthread_mutex_lock(m);
	uint32_t idx = ld32(rt_list_idx);
	volatile uint32_t *count = (volatile uint32_t *)(uintptr_t)(rt_list_count + 4 * idx);
	uint32_t c = *count;
	if (0x8000u - c <= 2) {
		ios_pthread_mutex_unlock(m);
		return;
	}
	*count = c + 3;
	volatile uint32_t *w = (volatile uint32_t *)(uintptr_t)(rt_list_base + (idx << 17) + 4 * c);
	w[2] = 0;
	w[1] = 0;
	w[0] = 0x27;
	ios_pthread_mutex_unlock(m);
	w[1] = ptr;
	w[2] = n;
}

typedef struct {
	const gs_pkt *p;
	const volatile uint32_t *tx;   /* ST + 0xf0 + 8 cx: TEX0 as FUN_00240bc0 gets it */
	uint32_t tex, known, base;
} run_ctx;

/* ---- the textures' filters (2026-11-03) ---------------------------------------------
 * The iOS version makes every texture of GS memory with GL_NEAREST for both
 * filters (FUN_00210a7c zeroes the object's indices into FUN_00210cd0's
 * tables 0x280918 and 0x280910), whatever TEX1 asks. The game asks TEX1 for
 * bilinear (MMAG 1, MMIN 1) on every texture of the stages and their effects,
 * of the hyper combos' backgrounds and of the menus' and the ranking's, and
 * for nearest on the fighters (counted 2026-11-03): magnified, those
 * backgrounds came out in blocks. So each texture bound for a run gets the
 * filters of its context's TEX1: the object's indices (+0x10 the MIN one,
 * +0x14 the MAG one) are set here, which FUN_00210cd0 reads when the replay
 * makes the texture, and when they change, the game's own command 0x1b
 * (FUN_002208fc; FUN_002110c8 on the replay) sets them on the texture made.
 * A mipmapped MMIN takes its base filter (the textures have one level).
 * Off with "nearestfilter" (the iOS version's look). */
static int filt_on;
static uint32_t fn_2208fc;

static void tex_filter(uint32_t tex, const volatile uint32_t *tx, uint32_t cl_lo)
{
	uint32_t t1 = tx[4], mmin = (t1 >> 6) & 7;   /* TEX1_cx, 0x10 bytes after TEX0_cx */
	uint32_t mn = mmin == 1 || mmin == 4 || mmin == 5, mg = (t1 >> 5) & 1;
	volatile uint32_t *o = (volatile uint32_t *)(uintptr_t)tex;
	if (clampfix_on) {
		uint32_t id = o[6];   /* FUN_00210cd0: glGenTextures writes the GL name at +0x18 (o[6]) */
		if (id > 0 && id < 16384) {
			uint32_t psm = (tx[0] >> 20) & 0x3fu;
			uint32_t tw = (tx[0] >> 26) & 0xfu;
			uint32_t th = ((tx[0] >> 30) & 3u) | ((tx[1] & 3u) << 2);
			/* CREDIT.TM2 (64x16) and CREDIT2.TM2 (128x32) sit flush on x=0/y=0
			 * with transparent padding at x=w-1/y=h-1; GL_REPEAT + GL_LINEAR
			 * wraps black letter outlines onto their right and bottom edges. */
			int credit_tm2 = psm == 0 && ((tw == 6 && th == 4) || (tw == 7 && th == 5));
			/* 2D fighter/boss/effect sprites use GL_NEAREST (mn=0, mg=0); always
			 * clamp them so 544p fractional scaling never wraps bottom/right edge
			 * pixels onto the top/left edge. */
			int sprite_clamp = (mn == 0 && mg == 0);
			uint32_t wms = cl_lo & 3u, wmt = (cl_lo >> 2) & 3u;
			gles_tex_wrap_hint(id, wms == 1 || wms == 2 || credit_tm2 || sprite_clamp,
			                   wmt == 1 || wmt == 2 || credit_tm2 || sprite_clamp);
		}
	}
	if (o[4] == mn && o[5] == mg)
		return;
	o[4] = mn;
	o[5] = mg;
	GUEST_CALL(fn_2208fc, tex, mn, mg);   /* clears the bind's dedupe: the bind is recorded after it */
}

/* FUN_00240bc0(&TEX0_cx), for the runs of the packets the game's code parses */
static int filt_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	*user = r->r[0];
	return SVC_RUN;
}

static void filt_after(svc_hook *h, uint32_t res[2], uint32_t user)
{
	(void)h;
	uint32_t st = ld32(rt_regs_ptr);
	if (res[0] && (user == st + 0xf0 || user == st + 0xf8)) {
		uint32_t cx = user == st + 0xf8;
		uint32_t cl_lo = ld32(st + 0x10 + 8 * cx);
		tex_filter(res[0], (const volatile uint32_t *)(uintptr_t)user, cl_lo);
	}
}

/* FUN_0022a68c at a run's end (0x22a818-0x22a896, on a frame drawn): the
 * texture, its bind by PSM, the strip */
static void run_end(run_ctx *rc, uint32_t start, uint32_t len)
{
	if (!rc->known) {
		if (tex_lookup(rc->tx[0], rc->tx[1], &rc->tex, 0))
			rc->known = 1;   /* the cache holds it as its last hit from now on */
		else
			rc->tex = (uint32_t)GUEST_CALL(fn_240bc0, (uint32_t)(uintptr_t)rc->tx);
	}
	uint32_t psm = (rc->tx[0] >> 20) & 0x3f;
	if (!rc->tex)
		bind(0);
	else if (psm - 0x13 < 2 || psm == 2 || psm == 0) {
		if (filt_on)
			tex_filter(rc->tex, rc->tx, rc->p->cl_lo);
		bind(rc->tex);
	}
	rec27(rc->base + start * VTX, len);
}

/* ---- FUN_0022ad5c natively -------------------------------------------------------------- */

static const uint8_t regs_tri[9] = { 1, 2, 5, 1, 2, 5, 1, 2, 5 }, regs_clip[9] = { 1, 2, 0xd, 1, 2, 5, 1, 2, 5 };

static uint32_t gs_run(const gs_pkt *p)
{
	const uint32_t *g = p->g;
	uint32_t *st = p->st, *ctx = (uint32_t *)(uintptr_t)rt_ctx;
	ctx[0] = 0;   /* the IMAGE flag (0x22ad8c) */
	/* tag 1's registers (0x22b80e, and the 8-byte memcpy calls of 0x22b94e and 0x22b962) */
	st[0x98 / 4] = g[4];
	st[0x9c / 4] = g[5];
	st[0xf0 / 4] = g[6];
	st[0xf4 / 4] = g[7];
	st[0x10 / 4] = g[8];
	st[0x14 / 4] = g[9];
	/* the REGLIST table as the last tags leave it ({register, 0} per entry,
	 * 0x22b706): tag 1's three entries are overwritten by tag 2's, and tag
	 * 2's by the clip tag's nine, NLOOP 0 or not */
	const uint8_t *rl = p->clip ? regs_clip : regs_tri;
	uint32_t nr = p->clip ? 9 : p->nreg2, *tab = ctx + 0x28 / 4;
	for (uint32_t k = 0; k < nr; k++) {
		tab[2 * k + 1] = 0;
		tab[2 * k] = rl[k];
	}

	/* the vertices */
	uint32_t *o = (uint32_t *)(uintptr_t)(rt_pool + p->cur * VTX);
	const int32_t off_l[2] = { (int32_t)(st[(0x160 + 8 * p->cx) / 4] & 0xfff0), (int32_t)(st[(0x164 + 8 * p->cx) / 4] & 0xfff0) };
	const uint32_t wm_l[2] = { p->wms ? ~0u : 0, p->wmt ? ~0u : 0 };
	const int32x2_t off = vld1_s32(off_l);
	const uint32x2_t wm = vld1_u32(wm_l);
	uint32_t t1 = st[(0x100 + 8 * p->cx) / 4], mmin = (t1 >> 6) & 7;
	int half = clampfix_on && (((t1 >> 5) & 1) || mmin == 1 || mmin == 4 || mmin == 5);
	if (p->v) {
		emit(p->va, o, p->v, off, wm, gs_flags);
		if (p->wms | p->wmt)
			clamp_pass(p->va, o, p->v, p, half);
	}
	if (p->c) {
		emit(p->vb, o + 6 * p->v, 3 * p->c, off, wm, gs_flags);
		if (p->wms | p->wmt)
			clamp_pass(p->vb, o + 6 * p->v, 3 * p->c, p, half);
	}
	if (pool_q) {   /* after the clamp: the hash is of the vertex as drawn */
		keep_q(p->va, o, p->cur, p->v);
		keep_q(p->vb, o + 6 * p->v, p->cur + p->v, 3 * p->c);
	}

	/* the last vertex's registers (RGBAQ 0x22b814, ST 0x22b828, FUN_0022ba74's
	 * XYZ), set before the flush as the game's parse sets them */
	if (p->n) {
		const uint32_t *l = p->c ? p->vb + 6 * (3 * p->c - 1) : p->va + 6 * (p->v - 1);
		st[0xb0 / 4] = l[0];
		st[0xb4 / 4] = l[1];
		st[0xd8 / 4] = l[2];
		st[0xdc / 4] = l[3];
		st[0x170 / 4] = l[4];
		st[0x174 / 4] = l[5];
	}

	/* The runs, as FUN_0022a68c's loop finds them (0x22a7d0-0x22a89a): a
	 * vertex with XYZ2 (noKick 0) ends a run when it is the last one or the
	 * next one has XYZ3, if a vertex of the run comes before it (r >= 1);
	 * every other vertex lengthens it. With tag 2's v vertices (XYZ2) and
	 * the clip tag's triangles (XYZ3, XYZ2, XYZ2), that is one run [0, v)
	 * when v >= 2, then one run per triangle, where a lone first vertex
	 * (v = 1) joins the first triangle's (4 vertices). */
	if (p->n >= 3 && ld32(rt_gate) == 0) {
		run_ctx rc = { p, (const volatile uint32_t *)(st + (0xf0 + 8 * p->cx) / 4), 0, 0, rt_pool + p->cur * VTX };
		uint32_t lead = p->v == 1;
		if (p->v >= 2)
			run_end(&rc, 0, p->v);
		for (uint32_t j = 0; j < p->c; j++, lead = 0)
			run_end(&rc, p->v + 3 * j - lead, 3 + lead);
	}

	/* the staging slots the game wrote and its tail zeroed (0x22ac9e: the 13
	 * zero words at 0x2834e8); the staged count and the lists stay 0 */
	memset((void *)(uintptr_t)rt_stage, 0, p->n * SG_SIZE);
	if (p->n >= 3)
		ctx[4] = p->cur + p->n;   /* 0x22a90a */
	return p->end;
}

/* ---- the hook ------------------------------------------------------------------------------ */

static int gs_hook(svc_hook *h, svc_regs *r, uint32_t *user);

#define P_PUSH8 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush.w\t{r8, r10, r11}\n"

SVC_HOOK_CODE(h_22ad5c, P_PUSH8);
svc_hook h_22ad5c = {
	.addr = 0x22ad5c, .nreloc = 8, .name = "gs:stageStrips", .before = gs_hook,
	.entry = h_22ad5c_entry, .tramp_fn = h_22ad5c_tramp, .nolock = 1,
};
SVC_HOOK_CODE(h_240bc0, P_PUSH8);
svc_hook h_240bc0 = {
	.addr = 0x240bc0, .nreloc = 8, .name = "gs:texFilter", .before = filt_before, .after = filt_after,
	.entry = h_240bc0_entry, .tramp_fn = h_240bc0_tramp, .nolock = 1,
};

/* FUN_0022ad5c(G): a GIF packet, from FUN_0022a4bc (0x22a642), FUN_0022a320
 * (0x22a458) or FUN_00229434 (0x229550), all on the PS2 thread; returns the
 * address after the packet's last tag */
static int gs_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	gs_pkt p;
	int why = gs_select((const uint32_t *)(uintptr_t)r->r[0], &p);
	if (why >= 0) {
		if (why == F_OVERFLOW) {
			static int told;
			if (!told++)
				tlog("gs: packet %u verts past pool end (cursor %u): game parse",
				     (unsigned)p.n, (unsigned)p.cur);
		}
		return SVC_RUN;
	}
	r->r[0] = gs_run(&p);
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* ---- installing ---------------------------------------------------------------------------- */

/* the code the native path stands for and the facts it relies on */
static const struct {
	uint32_t at;
	const char *hex;
} gs_sigs[] = {
	{ 0x22ad5c, "f0b503af2de9000d2ded088b" },   /* FUN_0022ad5c */
	{ 0x22b7d2, "dfe814f01c001f0029003700" },   /* its REGLIST tbh and table */
	{ 0x22a68c, "f0b503af2de9000d89b04df6" },   /* FUN_0022a68c */
	{ 0x22ba74, "f0b503af4df8048d8c464cf2" },   /* FUN_0022ba74 */
	{ 0x22bf40, "f0b503af2de900052ded068b" },   /* FUN_0022bf40 */
	{ 0x22bd34, "b0b546f6aa730246c0f2ac33" },   /* FUN_0022bd34 */
	{ 0x22be40, "a0b501af83b046f69a690246" },   /* FUN_0022be40 */
	{ 0x240bc0, "f0b503af2de9000d81b041f6" },   /* FUN_00240bc0 */
	{ 0x220670, "f0b503af2de9000d4ff2aa3a" },   /* FUN_00220670 */
	{ 0x2208fc, "f0b503af2de9000d82b00092" },   /* FUN_002208fc (cmd 0x1b) */
	{ 0x226ebc, "4bf23810c0f2483078448068" },   /* FUN_00226ebc */
	{ 0x220e4c, "272241f8202030462af0f6ec" },   /* FUN_00220de8's body (cmd 0x27) */
	/* the 13 zero words FUN_0022a68c's tail copies into the staging slots */
	{ 0x2834e8, "000000000000000000000000" }, { 0x2834f4, "000000000000000000000000" },
	{ 0x283500, "000000000000000000000000" }, { 0x28350c, "000000000000000000000000" },
	{ 0x283510, "000000000000000000000000" },
};

void mvc2_gs_install(void)
{
	if (svc_switch_file("nogsfast")) {
		tlog("gs: nogsfast: game parse");
		return;
	}
	for (unsigned i = 0; i < sizeof(gs_sigs) / sizeof(gs_sigs[0]); i++)
		if (!svc_code_matches(gs_sigs[i].at, gs_sigs[i].hex)) {
			tlog("gs: 0x%x mismatch: game parse", (unsigned)gs_sigs[i].at);
			return;
		}
	/* FUN_00220de8's entry, or mvc2_perf.c's patch on it (the overlap's
	 * rec27, installed first; its body was checked above) */
	if (!svc_code_matches(0x220de8, "f0b503af2de9000582464cf6") &&
	    *(const uint32_t *)(uintptr_t)svc_rt(0x220de8) != 0xf000f8dfu) {
		tlog("gs: FUN_00220de8 mismatch: game parse");
		return;
	}
	rt_regs_ptr = svc_rt(GS_REGS_PTR);
	rt_ctx = svc_rt(GS_CTX);
	rt_stage = svc_rt(GS_STAGE);
	rt_pool = svc_rt(GS_STRIPS);
	rt_gate = svc_rt(GS_GATE);
	rt_cache = svc_rt(TEX_CACHE);
	rt_mutex = svc_rt(LIST_MUTEX);
	rt_bind_on = svc_rt(BIND_ON);
	rt_bind_last = svc_rt(BIND_LAST);
	rt_bind_flag = svc_rt(BIND_FLAG);
	rt_list_idx = svc_rt(LIST_IDX);
	rt_list_count = svc_rt(LIST_COUNT);
	rt_list_base = svc_rt(LIST_BASE);
	fn_240bc0 = svc_rt(0x240bc0) | 1;
	fn_2208fc = svc_rt(0x2208fc) | 1;

	if (svc_hook_install(&h_22ad5c) != 0)
		return;
	if (svc_switch_file("noperspective"))
		tlog("gs: noperspective: perspective off");
	else if (!(pool_q = calloc(POOL_N, sizeof(*pool_q))))
		tlog("gs: pool Q alloc failed (%u KiB): perspective off", (unsigned)(POOL_N * sizeof(*pool_q) >> 10));
	else
		tlog("gs: perspective on");
	if (svc_switch_file("nearestfilter"))
		tlog("gs: nearestfilter: all nearest");
	else if (svc_hook_install(&h_240bc0) == 0) {
		filt_on = 1;
		clampfix_on = !svc_switch_file("noclampfix");
		tlog("gs: TEX1 filters on%s", clampfix_on ? "; clamp seam fix on" : "; noclampfix");
	}
	tlog("gs: strip packets native");
}
