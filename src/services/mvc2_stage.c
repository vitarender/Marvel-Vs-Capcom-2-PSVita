/* Native 3D stage vertex pipeline, fog strip stitching, aurora fix, and wide frustum. */
#include <psp2/kernel/processmgr.h>

#include <arm_neon.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl/gles.h"   /* gles_cull_seen */
#include "imports.h"
#include "log.h"
#include "services.h"

#define FLAG_A 0x33fcb3c   /* u8 (FUN_00064654): another projection path; the game's code then */
#define FLAG_B 0x33fc8c4   /* u32 (FUN_00060f58): a layer drawn without perspective; the game's code then */
#define REC 0x24           /* output record: x, y, z, w, rgba, u, v, fog, clip code */
#define SRC 0x24           /* input vertex: xyz, normal, rgba, u, v */

static int persp_clip;

/* ---- exact arithmetic --------------------------------------------------------------- */

static inline float n_mul(float a, float b) { return vget_lane_f32(vmul_f32(vdup_n_f32(a), vdup_n_f32(b)), 0); }
static inline float n_sub(float a, float b) { return vget_lane_f32(vsub_f32(vdup_n_f32(a), vdup_n_f32(b)), 0); }
static inline float f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t u32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* FUN_00015a44: out = A*B, out[4i+j] = ((A0 B0j + A1 B1j) + A2 B2j) + A3 B3j */
static void mat_mul(float *out, const float *a, const float *b)
{
	float32x4_t b0 = vld1q_f32(b), b1 = vld1q_f32(b + 4), b2 = vld1q_f32(b + 8), b3 = vld1q_f32(b + 12);
	for (int i = 0; i < 4; i++) {
		float32x4_t r = vmulq_n_f32(b0, a[4 * i]);
		r = vmlaq_n_f32(r, b1, a[4 * i + 1]);
		r = vmlaq_n_f32(r, b2, a[4 * i + 2]);
		r = vmlaq_n_f32(r, b3, a[4 * i + 3]);
		vst1q_f32(out + 4 * i, r);
	}
}

/* the material's colour: per byte floor(v * m / 255), as the umull 0x80808081 */
static inline uint32_t colmod(uint32_t v, uint32_t m)
{
	uint32_t r = 0;
	for (int k = 0; k < 32; k += 8) {
		uint32_t p = ((v >> k) & 0xff) * ((m >> k) & 0xff);
		r |= (uint32_t)(((uint64_t)p * 0x80808081u) >> 39) << k;
	}
	return r;
}

/* ---- FUN_00011634 ----------------------------------------------------------------------- */

/* a float's bits that a NEON compare would flush to zero and a VFP one
 * (with FPSCR.FZ 0) would not */
static inline int denormal(uint32_t u)
{
	return !(u & 0x7f800000) && (u & 0x7fffff);
}

/* 1 / W by VFP's vdiv, as the game's, for W in lane 1 of zw; the result in
 * lane 0. In asm: GCC moves the lane through an ARM register for the VFP
 * divide, and that move stalls. */
static inline float32x2_t vfp_recip_w(float32x2_t zw)
{
	register float32x2_t d asm("d1") = vrev64_f32(zw);   /* W in s2 */
	register float one asm("s0") = 1.0f;
	__asm__("vdiv.f32 s2, %1, s2" : "+w"(d) : "t"(one));
	return d;
}

static int xform4_on;          /* stage_xform4 (mvc2_xform.c) first; "nostagexform4" off */

static void xform_fog(const uint32_t *p, int flag_b)
{
	if (xform4_on && stage_xform4(p, flag_b))
		return;
	const uint32_t *desc = (const uint32_t *)(uintptr_t)p[0];
	uint8_t *out = (uint8_t *)(uintptr_t)p[7];
	float wv[16], m[16];
	mat_mul(wv, (const float *)(uintptr_t)p[1], (const float *)(uintptr_t)p[2]);   /* world * view */
	mat_mul(m, wv, (const float *)(uintptr_t)p[3]);                                /* * projection */
	int n = (int)desc[5];
	if (n >= 1) {
		const float *vp = (const float *)(uintptr_t)p[4];
		const float *tm = (const float *)(uintptr_t)(p[1] + 0x40);                 /* texture matrix */
		float32x4_t m0 = vld1q_f32(m), m1 = vld1q_f32(m + 4), m2 = vld1q_f32(m + 8), m3 = vld1q_f32(m + 12);
		float32x4_t v0 = vld1q_f32(vp), v1 = vld1q_f32(vp + 4), v2 = vld1q_f32(vp + 8);
		float32x4_t v3 = vmulq_n_f32(vld1q_f32(vp + 12), 1.0f);                       /* V[12+j] * w, w = 1 */
		float32x2_t t01 = vld1_f32(tm), t45 = vld1_f32(tm + 4), t1213 = vld1_f32(tm + 12);
		float32x2_t k89 = vmul_n_f32(vld1_f32(tm + 8), 0.0f);                         /* T[8+j] * c, c = +0 */
		float nearf = f32(p[11]), farf = f32(p[12]);
		float inv_fr = 1.0f / n_sub(farf, nearf);                                     /* NEON sub, VFP divide */
		uint32_t material = p[10];
		const uint8_t *src = (const uint8_t *)(uintptr_t)desc[4];
		uint8_t *rec = out + REC;
		if (!flag_b && !denormal(p[11]) && !denormal(p[12])) {
			/* The same operations, the compares as NEON masks and the branches
			 * as selects: nothing moves from NEON to the ARM registers, which
			 * stalls a Cortex-A9 for about 20 cycles each time (one move per
			 * value read or compared made the loop about 390 cycles a vertex).
			 * The masks give the VFP compares' results: every value compared
			 * is a NEON result (never a denormal), or near / far, checked
			 * above. 1/W is still VFP; for W 0 it is computed and thrown away. */
			static const uint32_t xy_l[4] = { ~0u, ~0u, 0, 0 }, blt_l[4] = { 1, 4, 0x10, 0 }, bgt_l[4] = { 2, 8, 0x20, 0 };
			const uint32x4_t xymask = vld1q_u32(xy_l), blt = vld1q_u32(blt_l), bgt = vld1q_u32(bgt_l);
			const float32x4_t one = vdupq_n_f32(1.0f), mone = vdupq_n_f32(-1.0f), zero = vdupq_n_f32(0.0f);
			const float32x4_t k1000 = vdupq_n_f32(1000.0f), kf = vdupq_n_f32(f32(0x3a83126f));
			const float32x4_t vfar = vdupq_n_f32(farf), vnear = vdupq_n_f32(nearf), vinv = vdupq_n_f32(inv_fr);
			for (int i = 0; i < n; i++, src += SRC, rec += REC) {
				const float *s = (const float *)src;
				__builtin_prefetch(src + 4 * SRC);
				float32x4_t sp = vld1q_f32(s);
				float32x4_t c = vmulq_lane_f32(m0, vget_low_f32(sp), 0);
				c = vmlaq_lane_f32(c, m1, vget_low_f32(sp), 1);
				c = vmlaq_lane_f32(c, m2, vget_high_f32(sp), 0);
				c = vaddq_f32(c, m3);
				float32x4_t W = vdupq_lane_f32(vget_high_f32(c), 1);
				float32x4_t xr = vmulq_lane_f32(c, vfp_recip_w(vget_high_f32(c)), 0);   /* X r, Y r, Z r */
				float32x4_t xf = vmulq_f32(c, vmulq_f32(vsubq_f32(k1000, W), kf));       /* X f, Y f */
				uint32x4_t usef = vandq_u32(vcgeq_f32(vdupq_lane_f32(vget_high_f32(xr), 0), one), vcltq_f32(W, k1000));
				float32x4_t xyz = vbslq_f32(vandq_u32(usef, xymask), xf, xr);
				uint32x4_t w0 = vceqq_f32(W, zero);
				xyz = vbslq_f32(w0, zero, xyz);
				float32x4_t w = vbslq_f32(w0, zero, W);
				uint32x4_t cl = vorrq_u32(vandq_u32(vcltq_f32(xyz, mone), blt), vandq_u32(vcgtq_f32(xyz, one), bgt));
				uint32x2_t cl2 = vpadd_u32(vget_low_u32(cl), vget_high_u32(cl));
				cl2 = vpadd_u32(cl2, cl2);
				float32x4_t sv = vmulq_lane_f32(v0, vget_low_f32(xyz), 0);
				sv = vmlaq_lane_f32(sv, v1, vget_low_f32(xyz), 1);
				sv = vmlaq_lane_f32(sv, v2, vget_high_f32(xyz), 0);
				sv = vaddq_f32(sv, v3);
				float *o = (float *)rec;
				vst1q_f32(o, sv);
				vst1q_lane_f32(o + 3, w, 0);
				((uint32_t *)rec)[4] = colmod(((const uint32_t *)src)[6], material);
				float32x2_t uvs = vld1_f32(s + 7);
				float32x2_t uv = vmul_lane_f32(t01, uvs, 0);
				uv = vmla_lane_f32(uv, t45, uvs, 1);
				uv = vadd_f32(uv, k89);
				uv = vadd_f32(uv, t1213);
				vst1_f32(o + 5, uv);
				float32x4_t fog = vmulq_f32(vsubq_f32(vfar, w), vinv);
				fog = vbslq_f32(vcgtq_f32(vnear, w), one, fog);
				fog = vbslq_f32(vcltq_f32(vfar, w), zero, fog);
				vst1q_lane_f32(o + 7, fog, 0);
				vst1_lane_u32((uint32_t *)rec + 8, cl2, 0);
			}
		} else for (int i = 0; i < n; i++, src += SRC, rec += REC) {
			const float *s = (const float *)src;
			/* FUN_00016654: ((M0 x + M1 y) + M2 z) + M3 */
			float32x4_t c = vmulq_n_f32(m0, s[0]);
			c = vmlaq_n_f32(c, m1, s[1]);
			c = vmlaq_n_f32(c, m2, s[2]);
			c = vaddq_f32(c, m3);
			float X = vgetq_lane_f32(c, 0), Y = vgetq_lane_f32(c, 1), Z = vgetq_lane_f32(c, 2);
			float W = vgetq_lane_f32(c, 3);
			float x, y, z, w;
			if (W == 0.0f) {
				x = z = w = f32(0);           /* integer zeros: a -0 W becomes +0 */
				y = flag_b ? -70.0f : f32(0);
			} else if (flag_b) {
				float r = 1.0f / W;
				x = n_mul(X, r);
				y = W < f32(0x3dcccccd) ? -70.0f : n_mul(Y, r);
				z = n_mul(Z, r);
				w = W;
			} else {
				float r = 1.0f / W;           /* VFP, as the game's */
				z = n_mul(Z, r);
				if (z >= 1.0f && W < 1000.0f) {
					float f = n_mul(n_sub(1000.0f, W), f32(0x3a83126f));
					x = n_mul(X, f);
					y = n_mul(Y, f);
				} else {
					x = n_mul(X, r);
					y = n_mul(Y, r);
				}
				w = W;
			}
			/* FUN_00012d48 with limit 1 (ordered compares: NaN sets nothing) */
			uint32_t clip = 0;
			if (x < -1.0f) clip = 1;
			if (x > 1.0f) clip = (clip & 1) | 2;
			if (y < -1.0f) clip |= 4;
			if (y > 1.0f) clip |= 8;
			if (z < -1.0f) clip |= 0x10;
			if (z > 1.0f) clip |= 0x20;
			/* FUN_000163e4: ((V0 x + V1 y) + V2 z) + V3 * 1 */
			float32x4_t sv = vmulq_n_f32(v0, x);
			sv = vmlaq_n_f32(sv, v1, y);
			sv = vmlaq_n_f32(sv, v2, z);
			sv = vaddq_f32(sv, v3);
			uint32_t *o = (uint32_t *)rec;
			o[0] = u32(vgetq_lane_f32(sv, 0));
			o[1] = u32(vgetq_lane_f32(sv, 1));
			o[2] = u32(vgetq_lane_f32(sv, 2));
			o[3] = u32(w);
			o[4] = colmod(((const uint32_t *)src)[6], material);
			/* FUN_000165a4 on {u, v, +0}: ((T0 u + T4 v) + T8 * 0) + T12 */
			float32x2_t uv = vmul_n_f32(t01, s[7]);
			uv = vmla_n_f32(uv, t45, s[8]);
			uv = vadd_f32(uv, k89);
			uv = vadd_f32(uv, t1213);
			o[5] = u32(vget_lane_f32(uv, 0));
			o[6] = u32(vget_lane_f32(uv, 1));
			/* fog: VFP compares on the raw near/far */
			if (farf < w)
				o[7] = 0;
			else if (nearf > w)
				o[7] = 0x3f800000;
			else
				o[7] = u32(n_mul(n_sub(farf, w), inv_fr));
			o[8] = clip;
		}
	}
	uint32_t *hdr = (uint32_t *)out;
	for (int k = 0; k < 9; k++)
		hdr[k] = desc[k];
	hdr[3] = 0x08003032;
	hdr[4] = (uint32_t)(uintptr_t)out + REC;
}

#define P_PUSH8 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush.w\t{r8, r10, r11}\n"

int xf_fog_hook(svc_hook *h, svc_regs *r, uint32_t *user);
SVC_HOOK_CODE(h_11634, P_PUSH8);
svc_hook h_11634 = {
	.addr = 0x11634, .nreloc = 8, .name = "stage:xformFog", .before = xf_fog_hook,
	.entry = h_11634_entry, .tramp_fn = h_11634_tramp, .nolock = 1,
};

static int xf_107a0_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	const uint32_t *p = (const uint32_t *)(uintptr_t)r->r[0];
	if (!xform4_on || !stage_xform4_107a0(p))
		return SVC_RUN;
	r->r[0] = p[7];
	return SVC_ANSWER;
}

static int xf_6724_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	const uint32_t *p = (const uint32_t *)(uintptr_t)r->r[0];
	if (!xform4_on || !stage_xform4_6724(p))
		return SVC_RUN;
	r->r[0] = p[7];
	return SVC_ANSWER;
}

static int xf_10538_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	const uint32_t *p = (const uint32_t *)(uintptr_t)r->r[0];
	if (!xform4_on || !stage_xform4_10538(p))
		return SVC_RUN;
	r->r[0] = p[7];
	return SVC_ANSWER;
}

SVC_HOOK_CODE(h_107a0, P_PUSH8);
static svc_hook h_107a0 = {
	.addr = 0x107a0, .nreloc = 8, .name = "stage:xform107a0", .before = xf_107a0_hook,
	.entry = h_107a0_entry, .tramp_fn = h_107a0_tramp, .nolock = 1,
};
SVC_HOOK_CODE(h_6724, P_PUSH8);
static svc_hook h_6724 = {
	.addr = 0x6724, .nreloc = 8, .name = "stage:xform6724", .before = xf_6724_hook,
	.entry = h_6724_entry, .tramp_fn = h_6724_tramp, .nolock = 1,
};
SVC_HOOK_CODE(h_10538, P_PUSH8);
static svc_hook h_10538 = {
	.addr = 0x10538, .nreloc = 8, .name = "stage:xform10538", .before = xf_10538_hook,
	.entry = h_10538_entry, .tramp_fn = h_10538_tramp, .nolock = 1,
};

/* Active stage fog parameters captured from FUN_00011634's p[9]/p[11]/p[12]:
 * p[9] packs (len << 24) | (R << 16) | (G << 8) | B where len in 1..128 is
 * the PVR2 fog table span (0xff / -1 disables fog), p[11] is near, p[12] far. */
static int stagefog_on;
static volatile int fog_valid;
static volatile uint32_t fog_argb;
static volatile float fog_near, fog_far;

int mvc2_stage_fog(float col[4], float *nearf, float *farf)
{
	if (!stagefog_on || !fog_valid || !mvc2_in_match())
		return 0;
	uint32_t c = fog_argb;
	col[0] = (float)((c >> 16) & 0xffu) * (1.0f / 255.0f);
	col[1] = (float)((c >> 8) & 0xffu) * (1.0f / 255.0f);
	col[2] = (float)(c & 0xffu) * (1.0f / 255.0f);
	col[3] = 1.0f;
	*nearf = fog_near;
	*farf = fog_far;
	return 1;
}

/* Last mesh transformed by xf_fog_hook, kept so triangles that cross W <= 0
 * (where FUN_00011634's z >= 1 && W < 1000 fallback replaces 1/W with
 * (1000 - W) / 1000 and breaks screen-space clipping) can be clipped in 4D
 * homogeneous clip space before perspective divide. */
static struct {
	uint32_t recs, n, src;
	const float *w, *v, *proj, *vp;
	int m_valid;
	float m[16];
} last_xf;

/* FUN_00011634(p): once per mesh, from FUN_0023ff98 */
int xf_fog_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	const uint32_t *p = (const uint32_t *)(uintptr_t)r->r[0];
	const uint32_t *desc = (const uint32_t *)(uintptr_t)p[0];
	if (mvc2_in_match()) {
		uint32_t argb = p[9], len = argb >> 24;
		float nf = f32(p[11]), ff = f32(p[12]);
		if (len >= 1u && len <= 128u && ff > nf + 1.0f && nf > 0.0f && ff < 1e20f) {
			fog_argb = argb;
			fog_near = nf;
			fog_far = ff;
			fog_valid = 1;
		} else {
			fog_valid = 0;
		}
	}
	if (*(volatile uint8_t *)(uintptr_t)svc_rt(FLAG_A) || desc[3] != 0x35) {
		last_xf.recs = 0;
		return SVC_RUN;
	}
	(void)user;
	int flag_b = *(volatile uint32_t *)(uintptr_t)svc_rt(FLAG_B) != 0;
	xform_fog(p, flag_b);
	if (persp_clip && !flag_b && (int)desc[5] > 0) {
		last_xf.recs = p[7] + REC;
		last_xf.n = desc[5];
		last_xf.src = desc[4];
		last_xf.w = (const float *)(uintptr_t)p[1];
		last_xf.v = (const float *)(uintptr_t)p[2];
		last_xf.proj = (const float *)(uintptr_t)p[3];
		last_xf.vp = (const float *)(uintptr_t)p[4];
		last_xf.m_valid = 0;
	} else {
		last_xf.recs = 0;
	}
	r->r[0] = p[7];
	r->r[1] = desc[5];
	r->r[2] = desc[6];   /* as the game's exit */
	r->r[3] = desc[7];
	return SVC_ANSWER;
}

/* ---- the strips sent as strips (FUN_00018f84's packets) ------------------------------ */
#define T1_LINK 0x69e8d8
#define TRI 72              /* 3 vertices of RGBAQ + ST + XYZ2 */
#define VTX 24

static uint32_t rt_t1;
static int merge_on;
static uint32_t rt_gate;

int merge_hook(svc_hook *h, svc_regs *r, uint32_t *user);
SVC_HOOK_CODE(h_224a8, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tstr\tr8, [sp, #-4]!\n");
svc_hook h_224a8 = {
	.addr = 0x224a8, .nreloc = 8, .name = "stage:mergeStrips", .before = merge_hook,
	.entry = h_224a8_entry, .tramp_fn = h_224a8_tramp, .nolock = 1,
};

/* FUN_000224a8(tpl): about to chain a template packet; T1's are FUN_00018f84's */
int merge_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t *t = (uint32_t *)(uintptr_t)r->r[0];
	if (!merge_on || r->r[0] != rt_t1)
		return SVC_RUN;
	uint32_t tag = t[0x10], f = tag & 0x7fff;
	int eop = (tag & 0x8000) != 0;
	if (f < 2 || (tag & ~0xffffu) || t[0x11] != 0x94000000 || t[0x12] != 0x21521521 || t[0x13] != 5)
		return SVC_RUN;
	uint8_t *data = (uint8_t *)t + 0x50, *clip = NULL;
	uint32_t c = 0, q_fast = (9 * f + 1) / 2;
	if (!eop) {
		clip = data + TRI * f + ((9 * f) & 1 ? 8 : 0);
		const uint32_t *ct = (const uint32_t *)clip;
		c = ct[0] & 0x7fff;
		if (ct[1] != 0x94000000 || ct[2] != 0x21521d21 || ct[3] != 5)
			return SVC_RUN;
	}
	if (t[0] != 0x70000000 + 4 + q_fast + (eop ? 0 : 1 + (9 * c + 1) / 2) || TRI * f > 0x4000)
		return SVC_RUN;
	/* in place: the vertex list never gets ahead of the triangles still to read */
	uint8_t *w = data + TRI;
	for (uint32_t i = 1; i < f; i++) {
		const uint8_t *tri = data + TRI * i;
		if (!memcmp(w - 2 * VTX, tri, 2 * VTX)) {
			memmove(w, tri + 2 * VTX, VTX);
			w += VTX;
		} else {
			memmove(w, tri, TRI);
			w += TRI;
		}
	}
	uint32_t v = (uint32_t)(w - data) / VTX;
	if (v == 3 * f)
		return SVC_RUN;   /* nothing joined: as it was */
	if ((3 * v) & 1) {
		memset(w, 0, 8);   /* the list's padding to a quadword */
		w += 8;
	}
	if (c)
		memmove(w, clip, 16 + TRI * c);   /* the clipped triangles' list, as it was */
	t[0] = 0x70000000 + 4 + (3 * v + 1) / 2 + (c ? 1 + (9 * c + 1) / 2 : 0);
	t[0x10] = v | (eop ? 0x8000 : 0);
	t[0x11] = 0x34000000;   /* REGLIST, NREG 3 */
	t[0x12] = 0x521;        /* RGBAQ, ST, XYZ2 */
	t[0x13] = 0;
	uint32_t ret = svc_hook_call_original(&h_224a8, &r->r[0], 1);
	t[0x12] = 0x21521521;
	t[0x13] = 5;
	r->r[0] = ret;
	return SVC_ANSWER;
}

int mesh_hook(svc_hook *h, svc_regs *r, uint32_t *user);
SVC_HOOK_CODE(h_23e2c8, P_PUSH8);
svc_hook h_23e2c8 = {
	.addr = 0x23e2c8, .nreloc = 8, .name = "stage:submit", .before = mesh_hook,
	.entry = h_23e2c8_entry, .tramp_fn = h_23e2c8_tramp, .nolock = 1,
};

/* ---- FUN_00018f84 natively -------------------------------------------------------------
 *
 * The strip submitter costs more than the transform did. For every triangle
 * it copies the three records into a stack struct and tests them, and
 * FUN_00018b24 encodes its three vertices with three softfp helper calls
 * each, so every vertex is encoded three times. Here it runs as native code
 * with the game's bits (NEON for the arithmetic and the conversions, as
 * above): each strip position is encoded once, with its reject bits as NEON
 * compare masks (fog_prep), and with the merge on the strips are written as
 * strips directly. The clipped triangles
 * (a few a frame) still go through the game's FUN_00012f30, and FUN_00022338
 * (TEX0 and CLAMP of the strip's texture) stays the game's. The packets are
 * written straight into the DMA buffer and chained natively (below); when
 * that cannot be done they are built in T1 and chained by the game's
 * FUN_000224a8, as the game does. "nostagefog" keeps the game's code. With
 * "stagecheck", every strip also runs through the game's code first and is
 * compared: on the T1 path, the packets both chain are captured at
 * FUN_000224a8 and compared byte for byte (and the templates after them)
 * without the merge, triangle for triangle with it; on the direct path, the
 * game's run is chained for real and compared with the DMA buffer and the
 * chain's state (fog_check_dma).
 */
#define T2_LINK 0x6a28d8      /* the clipped triangles' template, right after T1 */
#define GSV_LINK 0x57d570     /* G: field flag +0, z scale +0x30, x/y offsets +0x38c/+0x390, DMA buffer +0x3d8 */
#define TEXWORD_LINK 0x68bc70 /* the strip's texture: slot | CLUT slot << 16 */
#define RSTATE_LINK 0x68bcf4
#define TEXTAB_LINK 0x57d9cc  /* 0x40 per texture, tbp at +0x12 */
#define VIEW_LINK 0x51cbac    /* the viewport's scale and offset at +0x880 ... +0x8b8 */
#define ZTEST_LINK 0x33fc8c8
#define ZMODE_LINK 0x68a018   /* u8 */
#define GATE_LINK 0x33fac2d   /* u8: 1 on a frame not drawn */
#define CT 0x58               /* a clip triangle: xyzw x3, rgba x3, a spare word, uv x3 */
#define MAX_N 160             /* strip vertices done natively (the shipped stages: 98 at most) */
#define MAX_C ((0x4000 - 0x10) / TRI)

static int fog_on;
static uint32_t rt_t2, rt_gsv, rt_texword, rt_state, rt_textab, rt_view, rt_ztest, rt_zmode;

int mvc2_stage_id(void)
{
	return rt_zmode ? (int)(*(const volatile uint8_t *)(uintptr_t)rt_zmode & 0x1fu) : -1;
}
static uint32_t fn_22338, fn_12f30, fn_224a8;

typedef struct {
	float offx, offy, zscale, zmax;
	int field, ztest;
	float box[6];
	float gbox[6];                     /* the guard band's (guard_on), else box */
	float32x4_t sub, mul1, mul2, hi;   /* fog_prep's: x y z w at once */
} fog_ctx;

/* The guard band (2026-11-03): FUN_00018f84 clips every triangle that crosses
 * the screen box (x 1728-2368, y 1808-2288 in GS coordinates), so a stage's
 * floor and walls along the screen's edges were cut into hundreds of
 * triangles a frame, each one a packet's end, a run and a draw of its own.
 * The GS takes any X, Y of its 12-bit range, and the Vita's GPU clips what
 * leaves the screen, so a triangle is clipped only where it leaves that range
 * (16-4079) or the z planes. The screen box still rejects a triangle wholly
 * outside one of its planes, as before. Off with noguardband and under
 * stagecheck. */
static int guard_on;

static inline float n_add(float a, float b) { return vget_lane_f32(vadd_f32(vdup_n_f32(a), vdup_n_f32(b)), 0); }
static inline int32_t n_s32(float x) { return vget_lane_s32(vcvt_s32_f32(vdup_n_f32(x)), 0); }   /* RZ, saturating, NaN 0 */
static inline float n_f32(int32_t i) { return vget_lane_f32(vcvt_f32_s32(vdup_n_s32(i)), 0); }
static inline uint32_t ld32(uint32_t a) { return *(const volatile uint32_t *)(uintptr_t)a; }
static inline uint32_t ceil9(uint32_t x) { return (9 * x + 1) / 2; }   /* qwords of x triangles */

/* FUN_00018b24's vertex (and FUN_00018d74's): RGBAQ with R and B swapped and
 * Q = w, ST = (u w, v w), XYZ2 through FUN_000222b0 / 222d4 / 22304.
 * p: x y z w, c: rgba, uv: u v */
static inline void fog_encode(uint32_t *o, const uint32_t *p, uint32_t c, const uint32_t *uv, const fog_ctx *e)
{
	float w = f32(p[3]);
	o[0] = (c & 0xff00ff00u) | ((c & 0xff) << 16) | ((c >> 16) & 0xff);
	o[1] = p[3];
	o[2] = u32(n_mul(f32(uv[0]), w));
	o[3] = u32(n_mul(f32(uv[1]), w));
	float y = n_sub(f32(p[1]), e->offy);
	if (e->field == 0)
		y = n_mul(y, 0.5f);
	uint32_t ix = (uint32_t)n_s32(n_sub(f32(p[0]), e->offx)), iy = (uint32_t)n_s32(y);
	uint32_t iz = (uint32_t)n_s32(n_mul(n_mul(n_add(f32(p[2]), -1.0f), -0.5f), e->zscale));
	o[4] = (iy << 20) | (ix << 4);
	o[5] = iz | (uint32_t)((int32_t)(iy << 4) >> 16) | (uint32_t)((int32_t)(ix << 4) >> 31);
}

/* FUN_0001867c: 1 when the triangle is left out (NaN counts as inside) */
static inline int fog_out(float v)
{
	return v > 4096.0f || v < 0.0f;
}

static int fog_reject(const uint32_t *a, const uint32_t *b, const uint32_t *c, const fog_ctx *e)
{
	if (e->ztest) {
		float za = f32(a[2]), zb = f32(b[2]), zc = f32(c[2]);
		if (za > e->zmax || za < 0.0f || zb > e->zmax || zb < 0.0f || zc > e->zmax || zc < 0.0f)
			return 1;
	}
	if (fog_out(f32(a[0])) && fog_out(f32(b[0])) && fog_out(f32(c[0])))
		return 1;
	return fog_out(f32(a[1])) && fog_out(f32(b[1])) && fog_out(f32(c[1]));
}

/* FUN_00012dc0's outcode of one vertex against the screen box */
static inline uint32_t fog_code(const uint32_t *v, const float *b)
{
	float x = f32(v[0]), y = f32(v[1]), z = f32(v[2]);
	return (uint32_t)(x < b[0]) | (uint32_t)(x > b[1]) << 1 | (uint32_t)(y < b[2]) << 2 | (uint32_t)(y > b[3]) << 3 |
	       (uint32_t)(z < b[4]) << 4 | (uint32_t)(z > b[5]) << 5;
}

static uint32_t enc[MAX_N][6];   /* the strip positions' vertices, encoded once */
static uint8_t enc_f[MAX_N];     /* and their fog_prep bits | 0x80; 0: not yet */
static uint8_t clip_buf[2][64 * CT] __attribute__((aligned(8)));

/* fog_encode in NEON throughout (no NEON-to-ARM moves but one), and the
 * vertex's FUN_0001867c bits: 1, 2, 4 when x, y, z is outside; 8, 16, 32
 * when x, y, z is a denormal (a NEON compare flushes it, the game's VFP
 * compare may not: fog_reject then). The same operations as fog_encode:
 * x - offx and y - offy as there, z - 1 is z + -1, and the multiplies by 1
 * of the lanes the game does not multiply change no bits (the inputs are
 * NEON results already: no denormals, the default NaN). */
static inline uint32_t fog_prep(uint32_t *o, const uint32_t *p, uint32_t c, const uint32_t *uv, const fog_ctx *e)
{
	static const uint32_t out_l[4] = { 1, 2, 4, 0 }, den_l[4] = { 8, 16, 32, 0 };
	static const int32_t lo_l[2] = { 4, 20 }, hi_l[2] = { -31, -16 };
	float32x4_t v = vld1q_f32((const float *)p);   /* x y z w */
	uint32x4_t b = vreinterpretq_u32_f32(v);
	uint32x4_t out = vorrq_u32(vcgtq_f32(v, e->hi), vcltq_f32(v, vdupq_n_f32(0.0f)));
	uint32x4_t den = vandq_u32(vceqq_u32(vandq_u32(b, vdupq_n_u32(0x7f800000)), vdupq_n_u32(0)), vtstq_u32(b, vdupq_n_u32(0x007fffff)));
	uint32x4_t fl = vorrq_u32(vandq_u32(out, vld1q_u32(out_l)), vandq_u32(den, vld1q_u32(den_l)));
	uint32x2_t f2 = vpadd_u32(vget_low_u32(fl), vget_high_u32(fl));
	f2 = vpadd_u32(f2, f2);
	/* XYZ2: ix, iy, iz as FUN_000222b0 / 222d4 / 22304 and vcvt make them */
	int32x4_t ic = vcvtq_s32_f32(vmulq_f32(vmulq_f32(vsubq_f32(v, e->sub), e->mul1), e->mul2));
	int32x2_t xy = vget_low_s32(ic);
	int32x2_t sh = vshl_s32(xy, vld1_s32(lo_l));                         /* ix << 4, iy << 20 */
	uint32x2_t lo = vorr_u32(vreinterpret_u32_s32(sh), vrev64_u32(vreinterpret_u32_s32(sh)));
	int32x2_t ar = vshl_s32(vshl_n_s32(xy, 4), vld1_s32(hi_l));         /* (ix << 4) >> 31, (iy << 4) >> 16 */
	uint32x2_t hi = vorr_u32(vreinterpret_u32_s32(ar), vrev64_u32(vreinterpret_u32_s32(ar)));
	hi = vorr_u32(hi, vreinterpret_u32_s32(vget_high_s32(ic)));          /* | iz */
	vst1_u32(o + 4, vzip_u32(lo, hi).val[0]);
	/* ST: u w, v w */
	vst1_f32((float *)(o + 2), vmul_lane_f32(vld1_f32((const float *)uv), vget_high_f32(v), 1));
	o[0] = (c & 0xff00ff00u) | ((c & 0xff) << 16) | ((c >> 16) & 0xff);
	o[1] = p[3];
	return vget_lane_u32(f2, 0);
}

static inline uint32_t fog_pos(uint32_t k, const uint32_t *r, const fog_ctx *e)
{
	if (!enc_f[k])
		enc_f[k] = (uint8_t)(0x80 | fog_prep(enc[k], r, r[4], r + 5, e));
	return enc_f[k];
}

/* What the strip's context is made of: the viewport's scale and offset (x,
 * y, z), G's field flag, z scale and x/y offsets, FUN_0001867c's three
 * flags (the z test, FLAG_B and the z mode byte) */
#define CTX_KEY 14

static uint32_t rt_flagb;

static void fog_ctx_key(uint32_t *k)
{
	k[0] = ld32(rt_view + 0x880);
	k[1] = ld32(rt_view + 0x8b0);
	k[2] = ld32(rt_view + 0x894);
	k[3] = ld32(rt_view + 0x8b4);
	k[4] = ld32(rt_view + 0x8a8);
	k[5] = ld32(rt_view + 0x8b8);
	k[6] = ld32(rt_gsv);
	k[7] = ld32(rt_gsv + 0x30);
	k[8] = ld32(rt_gsv + 0x38c);
	k[9] = ld32(rt_gsv + 0x390);
	k[10] = ld32(rt_ztest);
	k[11] = ld32(rt_flagb);
	k[12] = *(const volatile uint8_t *)(uintptr_t)rt_zmode;
	k[13] = gles_wide_active() ? 1u : 0u;
}

/* the context from its words: FUN_00018f84's screen box (its 9 Advanced
 * SIMD operations, in its order), FUN_000222b0 / 222d4 / 22304's offsets
 * and scales, FUN_0001867c's z test, and fog_prep's vectors. Inline: the
 * caller's context must not have its address passed to a function, or GCC
 * reloads its vectors after every call and store of the strip loop. */
static inline __attribute__((always_inline)) void fog_ctx_from(const uint32_t *k, fog_ctx *e)
{
	float K = f32(0x3faaaaa8), sx = f32(k[0]), tx = f32(k[1]);
	float sy = f32(k[2]), ty = f32(k[3]);
	float sz = f32(k[4]), tz = f32(k[5]);
	e->box[0] = n_sub(tx, n_mul(sx, K));
	e->box[1] = n_add(e->box[0], n_mul(n_add(sx, sx), K));
	if (k[13]) {   /* WIDE in a match: widen the frustum box so the 3D stage fills 16:9 */
		e->box[0] = n_sub(e->box[0], 260.0f);
		e->box[1] = n_add(e->box[1], 260.0f);
	}
	e->box[2] = n_add(ty, sy);
	e->box[3] = n_add(e->box[2], n_mul(sy, -2.0f));
	e->box[4] = tz;
	e->box[5] = n_add(sz, tz);
	e->offx = n_f32((int32_t)k[8]);
	e->offy = n_f32((int32_t)k[9]);
	memcpy(e->gbox, e->box, sizeof(e->box));
	if (guard_on) {   /* what fog_encode can still write as a 12-bit X and Y (field 0 halves y) */
		float fy = (int32_t)k[6] == 0 ? 2.0f : 1.0f;
		e->gbox[0] = n_add(e->offx, 16.0f);
		e->gbox[1] = n_add(e->offx, 4079.0f);
		e->gbox[2] = n_add(e->offy, n_mul(16.0f, fy));
		e->gbox[3] = n_add(e->offy, n_mul(4079.0f, fy));
	}
	e->field = (int32_t)k[6];
	e->zscale = f32(k[7]);
	e->ztest = k[10] != 0;
	e->zmax = 1.0f;
	if (e->ztest && k[11]) {
		if ((k[12] & 0xff) != 7)
			e->ztest = 0;
		else
			e->zmax = f32(0x3f8147ae);
	}
	const float sub_l[4] = { e->offx, e->offy, 1.0f, 0.0f }, mul1_l[4] = { 1.0f, e->field == 0 ? 0.5f : 1.0f, -0.5f, 1.0f };
	const float mul2_l[4] = { 1.0f, 1.0f, e->zscale, 1.0f }, hi_l[4] = { 4096.0f, 4096.0f, e->zmax, 0.0f };
	e->sub = vld1q_f32(sub_l);
	e->mul1 = vld1q_f32(mul1_l);
	e->mul2 = vld1q_f32(mul2_l);
	e->hi = vld1q_f32(hi_l);
}

/* A triangle of strip positions k, k + 1, k + 2 (records r0, r1, r2), as
 * FUN_00018f84 decides: 1 into the batch, 0 clipped (*oc: FUN_00012dc0's
 * outcodes), -1 the batch ends. FUN_0001867c from the positions' bits: any
 * z outside, or all three x or all three y outside. */
static inline __attribute__((always_inline)) int fog_keep(uint32_t k, const uint32_t *r0, const uint32_t *r1,
                                                          const uint32_t *r2, const fog_ctx *e, uint32_t *oc)
{
	uint32_t fa = fog_pos(k, r0, e), fb = fog_pos(k + 1, r1, e), fc = fog_pos(k + 2, r2, e);
	int rej = (fa | fb | fc) & 0x38 ? fog_reject(r0, r1, r2, e)
	                                : (e->ztest && ((fa | fb | fc) & 4)) || (fa & fb & fc & 3);
	if (((r0[8] | r1[8] | r2[8]) & 0xff) == 0)
		return rej ? -1 : 1;   /* FUN_00018b24's test */
	if (rej)
		return -1;
	uint32_t o = fog_code(r2, e->box) | fog_code(r1, e->box) << 6 | fog_code(r0, e->box) << 12;
	if (o && (o & (o >> 12) & ((o >> 6) & 0x3f))) {
		*oc = o;
		return -1;   /* wholly outside one of the screen box's planes */
	}
	if (o && guard_on)   /* partly outside the screen: clipped only where it leaves the guard band */
		o = fog_code(r2, e->gbox) | fog_code(r1, e->gbox) << 6 | fog_code(r0, e->gbox) << 12;
	*oc = o;
	return !o ? 1 : 0;
}

/* A clipped triangle as the game's clip code takes it, cut plane by plane
 * by FUN_00012f30, and its parts that FUN_0001867c keeps encoded as
 * FUN_00018d74 does, at out + TRI * c. Returns the new count. The callers
 * hand it clip_ctx, a copy of their context (see fog_ctx_from). */
static fog_ctx clip_ctx;

/* Perspective-correct clipping (2026-11-03): FUN_00012f30 cuts a triangle at
 * a screen plane and interpolates its records' fields straight across the
 * screen, W and u, v included. The iOS transform's records hold W (the
 * depth) and u, v themselves, which are not linear on the screen (the PS2's
 * would be 1/W, u/W, v/W, which are), so every clipped vertex got a wrong W
 * and wrong texture coordinates: the stretched floors near the screen's
 * edges. The triangle is handed over as 1/W, u/W, v/W and its parts turned
 * back. Off with noperspective and under stagecheck (it compares the game's
 * clipping). */

static __attribute__((noinline)) uint32_t fog_clip(const uint32_t *r0, const uint32_t *r1, const uint32_t *r2,
                                                   uint32_t oc, const fog_ctx *e, uint8_t *out, uint32_t c)
{
	uint32_t *t = (uint32_t *)clip_buf[0];
	memcpy(t, r0, 16);
	memcpy(t + 4, r1, 16);
	memcpy(t + 8, r2, 16);
	t[12] = r0[4];
	t[13] = r1[4];
	t[14] = r2[4];
	t[15] = 0;
	t[16] = r0[5];
	t[17] = r0[6];
	t[18] = r1[5];
	t[19] = r1[6];
	t[20] = r2[5];
	t[21] = r2[6];
	int pc = persp_clip;
	for (int i = 0; pc && i < 3; i++) {
		float W = f32(t[4 * i + 3]);
		pc = W > 1e-20f && W < 1e20f;
	}
	for (int i = 0; pc && i < 3; i++) {
		float r = 1.0f / f32(t[4 * i + 3]);   /* VFP divide; the products NEON */
		t[4 * i + 3] = u32(r);
		t[16 + 2 * i] = u32(n_mul(f32(t[16 + 2 * i]), r));
		t[17 + 2 * i] = u32(n_mul(f32(t[17 + 2 * i]), r));
	}
	uint32_t m = (oc & 0x3f) | (oc >> 12) | ((oc >> 6) & 0x3f);
	int src = 0, cnt = 1;
	for (uint32_t pl = 0; pl < 6; pl++, m >>= 1) {
		if (!(m & 1))
			continue;
		int dst = src ^ 1;
		if (cnt < 1) {
			cnt = 0;
		} else {
			int kk = 0;
			for (int j = 0; j < cnt; j++)
				kk += (int)(uint32_t)GUEST_CALL(fn_12f30, (uint32_t)(uintptr_t)(clip_buf[dst] + kk * CT),
				                                u32(e->gbox[pl]), (uint32_t)(uintptr_t)(clip_buf[src] + j * CT), pl);
			cnt = kk;
		}
		src = dst;
	}
	for (int j = 0; j < cnt; j++) {   /* FUN_00018d74 */
		uint32_t *ct = (uint32_t *)(clip_buf[src] + j * CT);
		for (int vv = 0; pc && vv < 3; vv++) {   /* back to W, u, v */
			float r = f32(ct[4 * vv + 3]);
			if (!(r > 0.0f))
				continue;
			float W = 1.0f / r;
			ct[4 * vv + 3] = u32(W);
			ct[16 + 2 * vv] = u32(n_mul(f32(ct[16 + 2 * vv]), W));
			ct[17 + 2 * vv] = u32(n_mul(f32(ct[17 + 2 * vv]), W));
		}
		if (fog_reject(ct, ct + 4, ct + 8, e))
			continue;
		if (c >= MAX_C)
			continue;
		uint8_t *cp = out + TRI * c;
		for (int vv = 0; vv < 3; vv++)
			fog_encode((uint32_t *)cp + 6 * vv, ct + 4 * vv, ct[12 + vv], ct + 16 + 2 * vv, e);
		c++;
	}
	return c;
}

typedef struct {
	float x, y, z, w, u, v, r, g, b, a;
} hvert;

static int hclip_plane(const hvert *in, int n, hvert *out, const float *d)
{
	int m = 0;
	for (int i = 0; i < n; i++) {
		int j = (i + 1 == n) ? 0 : i + 1;
		float di = d[i], dj = d[j];
		int in_i = di >= 0.0f, in_j = dj >= 0.0f;
		if (in_i)
			out[m++] = in[i];
		if (in_i != in_j) {
			float denom = di - dj;
			float t = denom != 0.0f ? di / denom : 0.0f;
			if (t < 0.0f)
				t = 0.0f;
			else if (t > 1.0f)
				t = 1.0f;
			hvert c;
			c.x = in[i].x + t * (in[j].x - in[i].x);
			c.y = in[i].y + t * (in[j].y - in[i].y);
			c.z = in[i].z + t * (in[j].z - in[i].z);
			c.w = in[i].w + t * (in[j].w - in[i].w);
			c.u = in[i].u + t * (in[j].u - in[i].u);
			c.v = in[i].v + t * (in[j].v - in[i].v);
			c.r = in[i].r + t * (in[j].r - in[i].r);
			c.g = in[i].g + t * (in[j].g - in[i].g);
			c.b = in[i].b + t * (in[j].b - in[i].b);
			c.a = in[i].a + t * (in[j].a - in[i].a);
			out[m++] = c;
		}
	}
	return m;
}

static inline uint32_t hpack_rgba(float r, float g, float b, float a)
{
	int ir = (int)(r + 0.5f), ig = (int)(g + 0.5f), ib = (int)(b + 0.5f), ia = (int)(a + 0.5f);
	if (ir < 0) ir = 0; else if (ir > 255) ir = 255;
	if (ig < 0) ig = 0; else if (ig > 255) ig = 255;
	if (ib < 0) ib = 0; else if (ib > 255) ib = 255;
	if (ia < 0) ia = 0; else if (ia > 255) ia = 255;
	return (uint32_t)ir | ((uint32_t)ig << 8) | ((uint32_t)ib << 16) | ((uint32_t)ia << 24);
}

/* Clip a triangle straddling W <= 0 in 4D homogeneous clip space before
 * perspective divide, then pass each resulting positive-W sub-triangle through
 * fog_clip so screen/guardband clipping stays perspective-correct. */
static __attribute__((noinline)) uint32_t fog_clip_homog(const uint8_t *recs, const uint32_t *r0, const uint32_t *r1,
                                                         const uint32_t *r2, const fog_ctx *e, uint8_t *out, uint32_t c)
{
	if ((uint32_t)(uintptr_t)recs != last_xf.recs)
		return c;
	uint32_t i0 = (uint32_t)((const uint8_t *)r0 - recs) / REC;
	uint32_t i1 = (uint32_t)((const uint8_t *)r1 - recs) / REC;
	uint32_t i2 = (uint32_t)((const uint8_t *)r2 - recs) / REC;
	if (i0 >= last_xf.n || i1 >= last_xf.n || i2 >= last_xf.n)
		return c;
	if (!last_xf.m_valid) {
		float wv[16];
		mat_mul(wv, last_xf.w, last_xf.v);
		mat_mul(last_xf.m, wv, last_xf.proj);
		last_xf.m_valid = 1;
	}
	const float *m = last_xf.m, *vp = last_xf.vp;
	const uint32_t *rs[3] = { r0, r1, r2 };
	const uint32_t idx[3] = { i0, i1, i2 };
	hvert p0[6], p1[6];
	for (int k = 0; k < 3; k++) {
		const float *s = (const float *)(uintptr_t)(last_xf.src + idx[k] * SRC);
		p0[k].x = m[0] * s[0] + m[4] * s[1] + m[8] * s[2] + m[12];
		p0[k].y = m[1] * s[0] + m[5] * s[1] + m[9] * s[2] + m[13];
		p0[k].z = m[2] * s[0] + m[6] * s[1] + m[10] * s[2] + m[14];
		p0[k].w = m[3] * s[0] + m[7] * s[1] + m[11] * s[2] + m[15];
		p0[k].u = f32(rs[k][5]);
		p0[k].v = f32(rs[k][6]);
		uint32_t col = rs[k][4];
		p0[k].r = (float)(col & 0xffu);
		p0[k].g = (float)((col >> 8) & 0xffu);
		p0[k].b = (float)((col >> 16) & 0xffu);
		p0[k].a = (float)((col >> 24) & 0xffu);
	}
	/* Plane 1: W >= 1e-2 (strictly in front of camera) */
	float d[6];
	for (int k = 0; k < 3; k++)
		d[k] = p0[k].w - 1e-2f;
	int n = hclip_plane(p0, 3, p1, d);
	if (n < 3)
		return c;
	/* Plane 2 & 3: Z frustum bounds zmin <= sz <= zmax in 4D homogeneous space */
	float zmin = e->box[4];
	if (e->ztest && zmin < 0.0f)
		zmin = 0.0f;
	zmin += 1e-4f;
	if (vp[10] != 0.0f) {
		float kw = vp[14] - zmin;
		for (int k = 0; k < n; k++)
			d[k] = vp[10] * p1[k].z + kw * p1[k].w;
		n = hclip_plane(p1, n, p0, d);
		if (n < 3)
			return c;
		if (e->ztest) {
			float zmax = e->zmax - 1e-4f;
			float kw2 = zmax - vp[14];
			for (int k = 0; k < n; k++)
				d[k] = kw2 * p0[k].w - vp[10] * p0[k].z;
			n = hclip_plane(p0, n, p1, d);
			if (n < 3)
				return c;
			memcpy(p0, p1, (size_t)n * sizeof(p0[0]));
		}
	} else {
		memcpy(p0, p1, (size_t)n * sizeof(p0[0]));
	}
	uint32_t vr[6][7];
	for (int k = 0; k < n; k++) {
		float rw = 1.0f / p0[k].w;
		float x = p0[k].x * rw, y = p0[k].y * rw, z = p0[k].z * rw;
		vr[k][0] = u32(vp[0] * x + vp[4] * y + vp[8] * z + vp[12]);
		vr[k][1] = u32(vp[1] * x + vp[5] * y + vp[9] * z + vp[13]);
		vr[k][2] = u32(vp[2] * x + vp[6] * y + vp[10] * z + vp[14]);
		vr[k][3] = u32(p0[k].w);
		vr[k][4] = hpack_rgba(p0[k].r, p0[k].g, p0[k].b, p0[k].a);
		vr[k][5] = u32(p0[k].u);
		vr[k][6] = u32(p0[k].v);
	}
	for (int i = 1; i + 1 < n; i++) {
		const uint32_t *a = vr[0], *b = vr[i], *q = vr[i + 1];
		uint32_t o = fog_code(q, e->box) | fog_code(b, e->box) << 6 | fog_code(a, e->box) << 12;
		if (o && (o & (o >> 12) & ((o >> 6) & 0x3f)))
			continue;
		if (o && guard_on)
			o = fog_code(q, e->gbox) | fog_code(b, e->gbox) << 6 | fog_code(a, e->gbox) << 12;
		c = fog_clip(a, b, q, o, e, out, c);
	}
	return c;
}

static void fog_chain(uint32_t *t1)
{
	uint32_t a = (uint32_t)(uintptr_t)t1;
	if (!h_224a8.installed)
		GUEST_CALL(fn_224a8, a);
	else
		svc_hook_call_original(&h_224a8, &a, 1);
}

/* a batch's tags and qwords, as FUN_00018b24's and FUN_00018f84's flushes
 * write them (f triangles), or for the v vertices of the merged batch */
static void fog_close(uint32_t *t1, uint8_t *wp, uint32_t f, uint32_t v, int merge)
{
	t1[1] = 0;
	if (merge) {
		t1[0] = 0x70000004 + (3 * v + 1) / 2;
		t1[0x10] = v | 0x8000;
		t1[0x11] = 0x34000000;   /* REGLIST, NREG 3 */
		t1[0x12] = 0x521;        /* RGBAQ, ST, XYZ2 */
		t1[0x13] = 0;
		if ((3 * v) & 1)
			memset(wp, 0, 8);
	} else {
		t1[0] = 0x70000004 + ceil9(f);
		t1[0x10] = f | 0x8000;
		t1[0x11] = 0x94000000;
	}
}

/* ---- the packets written straight into the DMA buffer ----------------------------------
 *
 * FUN_000224a8 chains a packet built in T1: it takes 0x10 + 16 qwc bytes of
 * the open side's 1 MiB block with FUN_0002571c (a bump allocator, aligned to
 * 16), sets three of the template's words (word 0 | 0x80000000, word 2
 * FLUSHA, word 3 DIRECTHL with the qword count), copies it there and appends
 * it to channel 1 with FUN_00025d1c (prio 3). With the guest calls and the
 * copy that was about 1.85 us a packet on a PS Vita, 2.1 ms a frame.
 *
 * Nothing else allocates while a strip is submitted (FUN_00018f84 reaches the
 * allocator only through FUN_000224a8; FUN_00012f30 and FUN_00022338 do not
 * allocate) and every size is a multiple of 16, so a strip's packets lie back
 * to back from the aligned cursor on. Here each one is written in place
 * there, the cursor G+0x3e4 is moved past it when it is closed, and
 * FUN_00025d1c's writes are made natively: the side's pending count and
 * write index (chan[5+s], chan[7+s], which wraps at chan[1]), the packet's
 * address in the side's array (its handle chan[3+s] looked up in the table
 * at 0x51c008, as FUN_000199c8 does), its prio byte 3 when the channel's
 * entry of the prio table is in use, and the channel's id in the side's
 * ring at 0x333ac10. The addresses, the words and the state are the game's;
 * only the 8-byte pads after an odd list, which the game leaves holding T1's
 * old bytes, are zeros (FUN_0022ad5c skips them unread: 0x22ba14-0x22ba20).
 * A full list (chan[5+s] > chan[1] - 1, 0x25d50) gets the packet written and
 * the cursor moved but nothing appended, as FUN_000224a8 ignores the -1.
 *
 * The state is read again at every strip: FUN_0002601c may reset the chain
 * between meshes, and FUN_0001a154 flips the side between frames. When the
 * block has less than DMA_ROOM bytes left (more than a strip can write), or
 * a handle, index or prio entry is not one the game set up, the strip goes
 * through T1 and the game's FUN_000224a8, which then runs out (FUN_0002571c
 * hangs, kicking frames) or crashes where the game would. On a frame not
 * drawn (byte 0x33fac2d, FUN_00026200) FUN_000224a8 writes nothing, and
 * neither does this. "nodmadirect" builds every packet in T1 as before.
 */
#define G_SIDE 0x3d8          /* G's words: the side being filled, 0 or 1 */
#define G_BASE 0x3dc          /* its block */
#define G_END 0x3e0           /* the block's end */
#define G_CUR 0x3e4           /* FUN_0002571c's cursor */
#define CHAN_LINK 0x57d990    /* channel 1: id, capacity, callback, handles, counts, write and read indexes, prio entries */
#define HTAB_LINK 0x51c008    /* the handle table: count +0, 16-byte entries at *(+8), the block's address first */
#define PRIO_LINK 0x32aabf8   /* 6 entries of 0x18004: a word in use, then a byte per packet index */
#define RING_LINK 0x333ac10   /* 2 rings of 0x6000c: write index, read index, count, then channel ids */
#define RING_N 0x18000
#define DMA_ROOM 0x9000       /* more than a strip's packets can take, below */
#define DMA_K (DMA_ROOM / 0x50)   /* and so more than its number of packets (0x50 bytes at least each) */

/* A strip of MAX_N vertices makes at most (MAX_N - 1) / 2 + 1 packets (a
 * rejected triangle after every kept one, then the last packet), each a 0x50
 * byte header and an 8-byte pad; keeps MAX_N - 2 triangles at most, merged
 * or not; and the last packet's clipped part is a tag, a pad and MAX_C
 * triangles: 0x87e0 bytes. */
_Static_assert(((MAX_N - 1) / 2 + 1) * 0x58 + TRI * (MAX_N - 2) + 0x18 + TRI * MAX_C <= DMA_ROOM,
               "a strip's packets must fit in DMA_ROOM");

static int dma_on;
static uint32_t rt_chan, rt_htab, rt_prio, rt_ring;
static uint8_t clip_out[TRI * MAX_C] __attribute__((aligned(8)));   /* the clipped triangles, until the last packet */

/* a strip's packets in the DMA buffer */
typedef struct {
	uint32_t hdr[0x14];   /* words 4-0xf and 0x11-0x13 of each: tag 1, PRIM, TEX0, CLAMP, tag 2's NREG and REGS */
	uint32_t *pk;         /* the first packet: the aligned cursor */
	uint32_t *chan, *base, *ring;
	uint8_t *prio;        /* the prio entry's byte for packet index 0, or NULL */
	uint32_t s;           /* the side */
} fog_dma;

/* FUN_0002571c's and FUN_00025d1c's state for one strip: 1; 0 when the block
 * is short of room and -1 when the chain is not as the game set it up (the
 * T1 path then) */
static int dma_begin(fog_dma *d)
{
	const uint32_t *g = (const uint32_t *)(uintptr_t)rt_gsv;
	uint32_t s = g[G_SIDE / 4], cur = g[G_CUR / 4], end = g[G_END / 4];
	uint32_t p = (cur + 15) & ~15u;   /* 0x25734 */
	if (p < cur || p > end || end - p < DMA_ROOM)
		return 0;
	if (s > 1)
		return -1;   /* never: FUN_0001a154 flips it with eor #1 (0x1a33e) */
	uint32_t *chan = (uint32_t *)(uintptr_t)rt_chan, h = chan[3 + s], cap = chan[1], pe = chan[0xb + s];
	const uint32_t *tbl = (const uint32_t *)(uintptr_t)rt_htab;
	uint32_t *ring = (uint32_t *)(uintptr_t)(rt_ring + s * 0x6000c);
	/* FUN_000199c8: the entry when 0 <= h - 1 < count (signed), else no block,
	 * and FUN_00025d1c would store near 0 */
	if (h == 0 || (int32_t)(h - 1) < 0 || (int32_t)(h - 1) >= (int32_t)tbl[0])
		return -1;
	uint32_t base = ld32(tbl[2] + (h - 1) * 16);
	/* the indexes inside their arrays (a prio entry has a byte for 0x18000
	 * packets, as the ring has slots), and one of the 6 prio entries (the
	 * channel's is 3 or 4: FUN_00019ab4 makes channel 2 first) or none */
	if (!base || (base & 3) || !cap || cap > RING_N || chan[7 + s] >= cap || ring[0] >= RING_N || pe > 6)
		return -1;
	d->prio = NULL;
	if (pe) {
		uint8_t *e = (uint8_t *)(uintptr_t)(rt_prio + (pe - 1) * 0x18004);
		if (*(const uint32_t *)e)   /* in use (0x25d88) */
			d->prio = e + 4;
	}
	d->pk = (uint32_t *)(uintptr_t)p;
	d->chan = chan;
	d->base = (uint32_t *)(uintptr_t)base;
	d->ring = ring;
	d->s = s;
	return 1;
}

/* FUN_000224a8's header for the packet at pk of q qwords (the template's
 * words with its three edits), FUN_0002571c's bump past it and
 * FUN_00025d1c's append (prio 3: 0x224fa). Returns the next packet. */
static uint32_t *dma_chain(fog_dma *d, uint32_t *pk, uint32_t q, uint32_t tag)
{
	const uint32_t *h = d->hdr;
	vst1q_u32(pk + 4, vld1q_u32(h + 4));     /* tag 1, PRIM */
	vst1q_u32(pk + 8, vld1q_u32(h + 8));     /* PRIM, TEX0 */
	vst1q_u32(pk + 12, vld1q_u32(h + 12));   /* CLAMP, tag 1's pad */
	vst1q_u32(pk + 16, vld1q_u32(h + 16));   /* tag 2 */
	pk[0x10] = tag;
	pk[0] = 0xf0000000u | q;                 /* (0x70000000 + q) | 0x80000000: 0x224e2 */
	pk[1] = 0;
	pk[2] = 0x13000000;                      /* FLUSHA: 0x224ec */
	pk[3] = 0x51000000u | q;                 /* DIRECTHL: 0x224f0 */
	uint32_t at = (uint32_t)(uintptr_t)pk, next = at + 0x10 + 16 * q;
	((uint32_t *)(uintptr_t)rt_gsv)[G_CUR / 4] = next;   /* 0x25742 */
	uint32_t *c = d->chan, s = d->s;
	if (c[5 + s] <= c[1] - 1) {   /* else the list is full (0x25d50): not appended */
		c[5 + s]++;
		uint32_t i = c[7 + s];
		d->base[i] = at;          /* 0x25d64 */
		if (d->prio)
			d->prio[i] = 3;       /* 0x25d92 */
		c[7 + s] = i + 1;
		uint32_t *R = d->ring, w = R[0];
		R[3 + w] = c[0];          /* 0x25dc0: the channel's id */
		R[0] = w + 1 >= RING_N ? 0 : w + 1;
		R[2]++;
		if (c[7 + s] == c[1])
			c[7 + s] = 0;         /* 0x25de2 */
	}
	return (uint32_t *)(uintptr_t)next;
}

/* the batch at pk, whose list ends at wp, closed as FUN_00018b24's and
 * FUN_00018f84's flushes close T1 (f triangles, or v vertices merged), with
 * the c clipped triangles of clip_out after it in the strip's last packet,
 * and chained. Returns the next packet. */
static uint32_t *dma_close(fog_dma *d, uint32_t *pk, uint8_t *wp, uint32_t f, uint32_t v, int merge, uint32_t c)
{
	uint32_t q = 4 + (merge ? (3 * v + 1) / 2 : ceil9(f));
	if (merge ? (3 * v) & 1 : (9 * f) & 1) {
		memset(wp, 0, 8);   /* the list's pad: the game zeroes it before a clipped part, else sends T1's old bytes */
		wp += 8;
	}
	if (c) {
		uint32_t *t = (uint32_t *)wp;   /* T2's tag: NLOOP c, EOP, REGLIST, NREG 9 */
		t[0] = c | 0x8000;
		t[1] = 0x94000000;
		t[2] = 0x21521d21;
		t[3] = 5;
		memcpy(wp + 0x10, clip_out, TRI * c);
		wp += 0x10 + TRI * c;
		if ((9 * c) & 1) {
			memset(wp, 0, 8);   /* the game: T1's old bytes */
			wp += 8;
		}
		q += 1 + ceil9(c);
	}
	return dma_chain(d, pk, q, (merge ? v : f) | (c ? 0 : 0x8000));
}

/* FUN_00018f84(recs, n, idx): the strip's triangles into T1 (and T2 for the
 * clipped ones), chained a batch at a time; or with dma, into the DMA buffer
 * (and clip_out) */
static uint32_t fog_strip(const uint8_t *recs, uint32_t n, const uint16_t *idx, int merge, fog_dma *dma)
{
	uint32_t *t1 = (uint32_t *)(uintptr_t)rt_t1, *t2 = (uint32_t *)(uintptr_t)rt_t2;
	uint32_t texword = ld32(rt_texword), state = ld32(rt_state);
	uint32_t *pk = t1;                    /* the open packet */
	uint8_t *cp = (uint8_t *)t2 + 0x10;   /* the clipped triangles */
	if (dma) {
		/* the words FUN_00018f84 writes into T1, for every packet */
		uint32_t *h = dma->hdr;
		h[4] = 1;
		h[5] = 0x34000000;
		h[6] = 0x860;
		h[7] = 0;
		h[8] = 0x7c;
		h[9] = 0;
		h[0xe] = 0;
		h[0xf] = 0;
		h[0x10] = 0;
		h[0x11] = merge ? 0x34000000 : 0x94000000;
		h[0x12] = merge ? 0x521 : 0x21521521;
		h[0x13] = merge ? 0 : 5;
		/* TEX0 and CLAMP: FUN_00022338 writes all four words when it succeeds */
		if (!(uint32_t)GUEST_CALL(fn_22338, texword, (uint32_t)(uintptr_t)(h + 0xa), (uint32_t)(uintptr_t)(h + 0xc), state))
			return 0;
		if (*(const volatile uint8_t *)(uintptr_t)rt_gate == 1)
			return 1;   /* a frame not drawn: FUN_000224a8 would write and chain nothing */
		pk = dma->pk;
		cp = clip_out;
	} else {
		t1[1] = 0;
		t1[0] = 0x70000000 + ceil9(n) + 4;
		t1[3] = 0;
		t1[2] = 0;
		t1[5] = 0x34000000;   /* tag 1: NLOOP 1, REGLIST, NREG 3 */
		t1[4] = 1;
		t1[7] = 0;
		t1[6] = 0x860;        /* PRIM, TEX0_1, CLAMP_1 */
		t1[9] = 0;
		t1[8] = 0x7c;         /* PRIM */
		t1[0xb] = 0;
		t1[0xa] = 0;
		t1[0xd] = 0;
		t1[0xc] = 5;
		t1[0xe] = 0;
		t1[0xf] = 0;
		t1[0x10] = n | 0x8000;
		t1[0x11] = 0x94000000;
		t1[0x13] = 5;
		t1[0x12] = 0x21521521;
		t2[0] = n | 0x8000;
		t2[1] = 0x94000000;
		t2[2] = 0x21521d21;
		t2[3] = 5;
		if (!(uint32_t)GUEST_CALL(fn_22338, texword, (uint32_t)(uintptr_t)(t1 + 0xa), (uint32_t)(uintptr_t)(t1 + 0xc), state))
			return 0;
	}

	fog_ctx e;
	uint32_t key[CTX_KEY];
	fog_ctx_key(key);
	fog_ctx_from(key, &e);
	clip_ctx = e;   /* fog_clip's, once: e stays in registers in the loop */
	memset(enc_f, 0, n);
	uint8_t *wp = (uint8_t *)pk + 0x50;
	uint32_t f = 0, v = 0, c = 0, lastk = ~0u;
	for (uint32_t k = 0; k + 2 < n; k++) {
		uint32_t i0 = idx ? idx[k] : k, i1 = idx ? idx[k + 1] : k + 1, i2 = idx ? idx[k + 2] : k + 2;
		const uint32_t *r0 = (const uint32_t *)(recs + REC * i0), *r1 = (const uint32_t *)(recs + REC * i1);
		const uint32_t *r2 = (const uint32_t *)(recs + REC * i2);
		if (persp_clip && (uint32_t)(uintptr_t)recs == last_xf.recs &&
		    (f32(r0[3]) <= 0.0f || f32(r1[3]) <= 0.0f || f32(r2[3]) <= 0.0f)) {
			if (f >= 1) {
				if (dma) {
					pk = dma_close(dma, pk, wp, f, v, merge, 0);
				} else {
					fog_close(t1, wp, f, v, merge);
					fog_chain(t1);
				}
			}
			f = v = 0;
			wp = (uint8_t *)pk + 0x50;
			lastk = ~0u;
			if (f32(r0[3]) > 0.0f || f32(r1[3]) > 0.0f || f32(r2[3]) > 0.0f)
				c = fog_clip_homog(recs, r0, r1, r2, &clip_ctx, cp, c);
			continue;
		}
		uint32_t oc = 0;
		int keep = fog_keep(k, r0, r1, r2, &e, &oc);   /* 1: into the batch, 0: clipped, -1: the batch ends */
		if (keep > 0) {
			const uint32_t *a = enc[k], *b = enc[k + 1], *d = enc[k + 2];
			if (merge && f && (lastk + 1 == k || (!memcmp(wp - 2 * VTX, a, VTX) && !memcmp(wp - VTX, b, VTX)))) {
				memcpy(wp, d, VTX);
				wp += VTX;
				v += 1;
			} else {
				memcpy(wp, a, VTX);
				memcpy(wp + VTX, b, VTX);
				memcpy(wp + 2 * VTX, d, VTX);
				wp += TRI;
				v += 3;
			}
			f++;
			lastk = k;
		} else if (keep < 0) {
			if (f >= 1) {
				if (dma) {
					pk = dma_close(dma, pk, wp, f, v, merge, 0);
				} else {
					fog_close(t1, wp, f, v, merge);
					fog_chain(t1);
				}
			}
			f = v = 0;
			wp = (uint8_t *)pk + 0x50;
			lastk = ~0u;
		} else {
			c = fog_clip(r0, r1, r2, oc, &clip_ctx, cp, c);
		}
	}

	if (dma) {
		dma_close(dma, pk, wp, f, v, merge, c);   /* the game always sends this one, an empty one for f = c = 0 */
		return 1;
	}
	if (!c) {
		fog_close(t1, wp, f, v, merge);
	} else {
		if (merge) {
			t1[0x10] = v;   /* no EOP: the clipped triangles' tag follows */
			t1[0x11] = 0x34000000;
			t1[0x12] = 0x521;
			t1[0x13] = 0;
			if ((3 * v) & 1) {
				memset(wp, 0, 8);
				wp += 8;
			}
			t1[1] = 0;
			t1[0] = 0x70000005 + (3 * v + 1) / 2 + ceil9(c);
		} else {
			t1[0x10] = f;
			t1[0x11] = 0x94000000;
			if ((9 * f) & 1) {
				memset(wp, 0, 8);
				wp += 8;
			}
			t1[1] = 0;
			t1[0] = 0x70000005 + ceil9(f) + ceil9(c);
		}
		t2[0] = c | 0x8000;
		t2[1] = 0x94000000;
		/* a long one runs on from T1 into T2 itself, as the game's (its
		 * memcpy is memmove): the copy's end stays below the source's */
		memmove(wp, t2, 0x10 + TRI * c);
	}
	fog_chain(t1);
	return 1;
}

int fog_hook(svc_hook *h, svc_regs *r, uint32_t *user);
SVC_HOOK_CODE(h_18f84, P_PUSH8);
svc_hook h_18f84 = {
	.addr = 0x18f84, .nreloc = 8, .name = "stage:fogStrip", .before = fog_hook,
	.entry = h_18f84_entry, .tramp_fn = h_18f84_tramp, .nolock = 1,
};

/* FUN_00018f84(recs, n, idx): once per strip, from FUN_0023e2c8 */
int fog_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	uint32_t n = r->r[1], texword = ld32(rt_texword);
	/* the game's code when it would print an error (no texture, packet too big) */
	if (!fog_on || n > MAX_N ||
	    !*(const volatile uint16_t *)(uintptr_t)(rt_textab + (texword & 0xffff) * 0x40 - 0x2e))
		return SVC_RUN;
	const uint8_t *recs = (const uint8_t *)(uintptr_t)r->r[0];
	const uint16_t *idx = (const uint16_t *)(uintptr_t)r->r[2];
	fog_dma d;
	int direct = dma_on && dma_begin(&d) > 0;
	r->r[0] = fog_strip(recs, n, idx, merge_on, direct ? &d : NULL);
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* ---- a fog mesh's strips in as few packets as possible (the mesh path) ---------------------
 *
 * FUN_0023e2c8 hands a fog mesh (kind 0x21000 or 0x421000, format
 * 0x08003032) to FUN_00018f84 a strip at a time, and every strip ends with a
 * packet of its own, an empty one when nothing of it is drawn: about 1,150
 * packets a frame for 160 meshes in the character select. Each packet costs
 * the GS emulation its front end and a run (a bind test and a cmd 0x27 under
 * the list mutex) and the replay a draw command; each strip costs a hook
 * entry, a FUN_00022338 guest call and the strip's context.
 *
 * Here FUN_0023e2c8's strip loop runs natively for those meshes and writes
 * the strips into one packet as one long strip, with the native strip
 * path's encoding, reject bits, outcodes and clip code (fog_keep, fog_clip)
 * and zero-area stitch triangles between the batches (a batch is what that
 * path sends as one packet). A batch always starts at an even place in the
 * long strip: the stitch is the last vertex and the batch's first, and the
 * first once more when the count is odd. So every triangle keeps the parity
 * of its place, and with it its winding, its provoking vertex and the order
 * of its attributes, and every stitch triangle has two vertices equal byte
 * for byte: no pixel in the GS emulation, in VitaRender or in the batcher's
 * triangle list. The packet is today's GIF tag pair (PRIM, TEX0, CLAMP;
 * then RGBAQ, ST, XYZ2 a vertex), a shape mvc2_gs.c and gscheck already
 * take, and the GS emulation makes its strip one run. The packet is closed:
 *
 *  - after a strip with clipped triangles: its clip tag ends the packet, so
 *    they are drawn right after their strip, as today;
 *  - when TEX0 or CLAMP change (the four words, not the texture word: two
 *    materials with one texture share a packet);
 *  - before a strip that the game's code submits (more than MAX_N vertices,
 *    or no texture), since it allocates at the cursor;
 *  - when the packet and the next strip at its largest could pass DMA_ROOM
 *    bytes (which also keeps a packet below gscheck's 2,048 vertices);
 *  - at the mesh's end.
 *
 * After a close dma_begin checks the room and the chain again before the
 * next packet; when it fails, the rest of the mesh goes through T1 and the
 * game's FUN_000224a8 a strip at a time. The triangles are drawn in today's
 * order, and the mesh leaves today's GS state: the last vertex is the last
 * strip's, and when the last packet here does not have the header of the
 * last strip that sends a packet today, an empty packet with it (the game's
 * own empty packet) ends the mesh. FUN_00021880(4, texture)'s two stores
 * (*0x68bc70 and the first word of the table at 0x5899cc) are made natively:
 * once a mesh for kind 0x21000, once a strip for kind 0x421000, whose strip
 * 2 is left out when FUN_00026158's word is set. The strip context is built
 * again only when one of its 13 words changes, and FUN_00022338 runs once
 * per texture word in a mesh (it reads only the texture and CLUT tables,
 * which nothing changes between the strips).
 *
 * "nostagemesh" keeps a packet a strip; with fpslog, "meshab" flips between
 * the two at every report. With "stagecheck", every mesh first runs as
 * today (the game's loop, its strips through fog_hook and checked there)
 * from a snapshot of the chain; its packets are copied, the state is put
 * back and the mesh path runs for real. Both are cut into triangles as
 * FUN_0022a68c cuts its runs (in GL order, the odd ones with their first two
 * vertices swapped), leaving out those with two equal vertices: they must be
 * the same triangles with the same PRIM, TEX0 and CLAMP in the same order,
 * leave the same last header, last vertex and texture words, take no more
 * bytes, and be well formed packets, chained as FUN_00025d1c chains them.
 * With stagebench, one mesh in 128 runs 8 times more into a buffer of ours.
 */
#define K_PLAIN 0x21000       /* a mesh of one texture (its first material's) */
#define K_MAT 0x421000        /* a material a strip */
#define FMT_FOG 0x08003032    /* FUN_00011634's output */
#define MAT_LINK 0x51c22c     /* the materials (slot 0x298420): 0x4c each, the texture word at +0x44 */
#define TAB0_LINK 0x5899cc    /* FUN_00021880's table (slot 0x298410): state 4's word first */
#define SKIP2_LINK 0x33fac30  /* FUN_00026158's word */
#define MESH_TEX 4            /* texture words a mesh keeps FUN_00022338's answer for */
#define MESH_K 4096           /* stagecheck: packets a mesh's check follows */
#define MESH_BUF 0x40000      /* and bytes of today's packets it keeps */

/* A strip of n vertices adds at most 3 (n - 1) vertices to a packet with its
 * stitches (a kept triangle takes 3 at most and a batch's start 3 more, and
 * every batch but the first follows a rejected triangle), the list's pad,
 * and its clipped part: a tag, MAX_C triangles, a pad. */
static inline uint32_t strip_room(uint32_t n)
{
	return VTX * 3 * (n > 1 ? n - 1 : 0) + 8 + 0x10 + TRI * MAX_C + 8;
}
_Static_assert(0x50 + VTX * 3 * (MAX_N - 1) + 0x20 + TRI * MAX_C <= DMA_ROOM, "a new packet must take any strip");
_Static_assert((DMA_ROOM - 0x50) / VTX <= 2048, "gscheck (CHECK_N 2048) must take every packet");

static int mesh_on, aurora_on;
static uint32_t rt_mat, rt_tab0, rt_skip2;

/* FUN_00022338's answer for a texture word in this mesh */
typedef struct {
	uint32_t texword, ok;   /* ok: 1 its words, 0 it failed, 2 no tbp (the game's code then, as fog_hook) */
	uint32_t w[4];          /* TEX0, CLAMP */
} mesh_tex;

static uint32_t rt_textab_ptr, rt_cluttab_ptr;

/* Native replacement for FUN_00022338(texword, out_tex0, out_clamp, state):
 * builds GS TEX0 and CLAMP directly from the runtime texture (0x2983c0) and
 * CLUT (0x2983a4) tables, eliminating per-mesh ARM guest calls. */
static inline int tex_build_22338(uint32_t texword, uint32_t *out_tex0, uint32_t *out_clamp, uint32_t state)
{
	uint32_t tid = texword & 0xffffu;
	if (!tid)
		return 0;
	uint32_t tab = ld32(rt_textab_ptr);
	const uint8_t *e = (const uint8_t *)(uintptr_t)(tab + ((tid - 1u) & 0xffffu) * 0x40u);
	uint16_t tbp_u;
	memcpy(&tbp_u, e + 0x12, 2);
	if (!tbp_u)
		return 0;
	int16_t w16, h16, tw16, th16;
	uint32_t psm;
	memcpy(&w16, e + 0x18, 2);
	memcpy(&h16, e + 0x1a, 2);
	memcpy(&tw16, e + 0x14, 2);
	memcpy(&th16, e + 0x16, 2);
	memcpy(&psm, e + 0x1c, 4);
	int32_t w32 = w16;
	uint32_t tbw_u = (uint32_t)(w32 + ((w32 >> 31) & 63)) >> 6;
	int16_t tbw16 = (tbw_u & 0xffffu) ? (int16_t)tbw_u : 1;
	uint64_t tex0 = (uint64_t)(int64_t)(int16_t)tbp_u |
	                ((uint64_t)(int64_t)tbw16 << 14) |
	                ((uint64_t)psm << 20) |
	                ((uint64_t)(int64_t)tw16 << 26) |
	                ((uint64_t)(int64_t)th16 << 30) |
	                (1ULL << 34);
	if (e[4] & 4u) {
		uint32_t ctab = ld32(rt_cluttab_ptr);
		uint32_t coff = (texword >> 10) & 0x3fffc0u;
		const uint8_t *ce = (const uint8_t *)(uintptr_t)(ctab + coff);
		int16_t cbp16;
		uint32_t cpsm;
		memcpy(&cbp16, ce - 46, 2);
		memcpy(&cpsm, ce - 36, 4);
		uint32_t hi = (uint32_t)(tex0 >> 32);
		hi |= ((uint32_t)(int32_t)cbp16 << 5) | (cpsm << 19) | 0x40000000u;
		tex0 = (tex0 & 0xffffffffULL) | ((uint64_t)hi << 32);
	}
	out_tex0[0] = (uint32_t)tex0;
	out_tex0[1] = (uint32_t)(tex0 >> 32);
	if (!(state & 0x60000u)) {
		out_clamp[0] = 0;
		out_clamp[1] = 0;
	} else {
		uint64_t cl = 10ULL | ((uint64_t)(int64_t)w16 << 14) | ((uint64_t)(uint32_t)(int32_t)h16 << 34);
		out_clamp[0] = (uint32_t)cl;
		out_clamp[1] = (uint32_t)(cl >> 32);
	}
	return 1;
}

static mesh_tex *mesh_tex_get(mesh_tex *tc, uint32_t *nt, uint32_t texword, uint32_t state)
{
	for (uint32_t i = 0; i < *nt; i++)
		if (tc[i].texword == texword)
			return &tc[i];
	mesh_tex *t = &tc[*nt < MESH_TEX ? (*nt)++ : MESH_TEX - 1];
	t->texword = texword;
	if (!*(const volatile uint16_t *)(uintptr_t)(rt_textab + (texword & 0xffff) * 0x40 - 0x2e))
		t->ok = 2;
	else
		t->ok = (uint32_t)tex_build_22338(texword, t->w, t->w + 2, state);
	return t;
}

/* the strip context, built again only when its words changed */
static fog_ctx ctx_last;
static uint32_t ctx_key_last[CTX_KEY];
static int ctx_valid;

static const fog_ctx *mesh_ctx(void)
{
	uint32_t k[CTX_KEY];
	fog_ctx_key(k);
	if (!ctx_valid || memcmp(k, ctx_key_last, sizeof(k))) {
		fog_ctx_from(k, &ctx_last);
		memcpy(ctx_key_last, k, sizeof(k));
		ctx_valid = 1;
	}
	return &ctx_last;
}

/* the open packet at d->pk, whose list ends at wp (v vertices, F triangles),
 * closed with the strip's c clipped triangles of clip_out and chained */
static void mesh_close(fog_dma *d, uint8_t *wp, uint32_t F, uint32_t v, uint32_t c)
{
	dma_close(d, d->pk, wp, F, v, 1, c);
}

/* FUN_0023e2c8's strip loop for a fog mesh (hdr: kind, strips, the strip
 * stream, the records), d from dma_begin at the cursor. */
static void mesh_fog(const uint32_t *hdr, fog_dma *d)
{
	uint32_t kind = hdr[0];
	int32_t ns = (int32_t)hdr[1];
	const uint16_t *p = (const uint16_t *)(uintptr_t)hdr[2];
	const uint8_t *recs = (const uint8_t *)(uintptr_t)hdr[4];
	volatile uint32_t *tw = (volatile uint32_t *)(uintptr_t)rt_texword, *tw0 = (volatile uint32_t *)(uintptr_t)rt_tab0;
	uint32_t *h = d->hdr;
	uint32_t tex = 0, skip2 = 0;
	if (kind == K_PLAIN) {
		tex = ld32(rt_mat + 0x44);
		*tw = tex;    /* FUN_00021880(4, tex) at 0x23e66c: its stores at 0x21b4c and 0x21b5e */
		*tw0 = tex;
	} else {
		skip2 = ld32(rt_skip2);   /* FUN_00026158 at 0x23fb66 */
	}
	/* Stage 7 (River / Glacier) aurora borealis fix: the PS2/iOS port's STG07
	 * draws its three 28-vertex aurora curtains using a grayscale luminance
	 * texture (A=255) with 0xffffffff vertices and full additive blending
	 * (ALPHA_1 = 0x48), blowing them out to solid white because the arcade's
	 * animated per-vertex RGB wave was dropped in the PS2 conversion. Restore
	 * the 3-channel iridescent sine shimmer (independent R/G/B phase speeds
	 * across vertices and curtains) in a soft luminous range so additive
	 * overlapping glows richly without clipping to flat white. */
	static uint8_t aurora_recs[28 * REC];
	static uint32_t aurora_last_us, aurora_curtain;
	if (aurora_on && kind == K_PLAIN && ns == 1 && mvc2_in_match() &&
	    (*(const volatile uint8_t *)(uintptr_t)rt_zmode & 0x1fu) == 7u && (p[0] & 0x3fff) == 28) {
		const uint16_t *aidx = p + 1;
		int all_white = 1;
		for (uint32_t k = 0; k < 28; k++) {
			if (aidx[k] >= 28 || ((const uint32_t *)(recs + REC * aidx[k]))[4] != 0xffffffffu) {
				all_white = 0;
				break;
			}
		}
		if (all_white) {
			memcpy(aurora_recs, recs, 28 * REC);
			uint64_t now_us = sceKernelGetProcessTimeWide();
			uint32_t low_us = (uint32_t)now_us;
			if ((uint32_t)(low_us - aurora_last_us) > 4000u)
				aurora_curtain = 0;
			aurora_last_us = low_us;
			float c_off = (float)(aurora_curtain++ % 3u) * 1.15f;
			float t = (float)(now_us % 120000000ULL) * 1e-6f;
			for (uint32_t k = 0; k < 28; k++) {
				uint32_t *rv = (uint32_t *)(aurora_recs + REC * k);
				float u = f32(rv[5]);
				float step = (float)(k >> 1) * 0.42f + u * 2.2f + c_off;
				float r = 90.0f + 64.0f * sinf(t * 1.10f + step);
				float g = 106.0f + 64.0f * sinf(t * 0.55f + step * 1.12f + 2.0944f);
				float b = 98.0f + 64.0f * sinf(t * 0.275f + step * 0.88f + 4.1888f);
				uint32_t cr = (uint32_t)(r + 0.5f);
				uint32_t cg = (uint32_t)(g + 0.5f);
				uint32_t cb = (uint32_t)(b + 0.5f);
				rv[4] = (0xd8u << 24) | (cr << 16) | (cg << 8) | cb;   /* 0xAARRGGBB: fog_prep swaps R/B */
			}
			recs = aurora_recs;
		}
	}
	uint32_t state = ld32(rt_state);
	fog_ctx e = *mesh_ctx();   /* a copy of its own, as fog_strip's (see fog_ctx_from) */
	clip_ctx = e;   /* fog_clip's, once a mesh (a T1 strip below rewrites it with the same values) */
	mesh_tex tc[MESH_TEX];
	uint32_t nt = 0;
	/* the words FUN_00018f84 writes into T1, merged; TEX0 and CLAMP a packet */
	h[4] = 1;
	h[5] = 0x34000000;
	h[6] = 0x860;
	h[7] = 0;
	h[8] = 0x7c;
	h[9] = 0;
	h[0xe] = 0;
	h[0xf] = 0;
	h[0x10] = 0;
	h[0x11] = 0x34000000;
	h[0x12] = 0x521;
	h[0x13] = 0;
	int direct = 1, fresh = 1, open = 0;
	uint32_t v = 0, F = 0;
	uint8_t *wp = NULL;
	for (int32_t s = 0; s < ns; s++) {
		uint32_t n = p[0] & 0x3fff;
		const uint16_t *idx;
		if (kind == K_PLAIN) {
			idx = p + 1;
			p += 1 + n;
		} else {
			uint32_t mat = p[1];
			idx = p + 2;
			p += 2 + n;
			if (skip2 && s == 2)
				continue;   /* 0x23fbd2: neither call, the stream goes on */
			tex = ld32(rt_mat + mat * 0x4c + 0x44);
			*tw = tex;      /* FUN_00021880(4, tex) at 0x23fb9a and 0x23fbe6 */
			*tw0 = tex;
		}
		mesh_tex *t = n > MAX_N ? NULL : mesh_tex_get(tc, &nt, tex, state);
		if (!t || t->ok == 2) {
			/* the game's FUN_00018f84, as fog_hook leaves it to it; it
			 * allocates at the cursor, so the open packet goes first */
			if (open && v)
				mesh_close(d, wp, F, v, 0);
			open = fresh = 0;
			svc_hook_call_original(&h_18f84, (const uint32_t[]){ (uint32_t)(uintptr_t)recs, n, (uint32_t)(uintptr_t)idx }, 3);
			continue;
		}
		if (!t->ok)
			continue;   /* FUN_00022338 failed: today's strip sends nothing either */
		if (open && memcmp(h + 0xa, t->w, 16)) {   /* another TEX0 or CLAMP */
			if (v) {
				mesh_close(d, wp, F, v, 0);
				open = fresh = 0;
			} else {
				memcpy(h + 0xa, t->w, 16);   /* nothing in it yet */
			}
		}
		if (open && v && (uint32_t)(wp - (uint8_t *)d->pk) + strip_room(n) > DMA_ROOM) {
			mesh_close(d, wp, F, v, 0);
			open = fresh = 0;
		}
		if (!open && direct) {
			if (!fresh) {
				int b = dma_begin(d);
				if (b <= 0)
					direct = 0;
				fresh = b > 0;
			}
			if (direct) {
				memcpy(h + 0xa, t->w, 16);
				wp = (uint8_t *)d->pk + 0x50;
				v = F = 0;
				open = 1;
			}
		}
		if (!direct) {
			/* through T1 and the game's FUN_000224a8, as fog_hook does when
			 * dma_begin fails: today's packets for this strip */
			fog_strip(recs, n, idx, 1, NULL);
			continue;
		}

		/* the strip's triangles, as fog_strip takes them; a rejected one ends
		 * the batch, and the next kept one starts another after a stitch */
		memset(enc_f, 0, n);
		uint32_t f = 0, c = 0, lastk = ~0u;
		for (uint32_t k = 0; k + 2 < n; k++) {
			const uint32_t *r0 = (const uint32_t *)(recs + REC * idx[k]), *r1 = (const uint32_t *)(recs + REC * idx[k + 1]);
			const uint32_t *r2 = (const uint32_t *)(recs + REC * idx[k + 2]);
			if (persp_clip && (uint32_t)(uintptr_t)recs == last_xf.recs &&
			    (f32(r0[3]) <= 0.0f || f32(r1[3]) <= 0.0f || f32(r2[3]) <= 0.0f)) {
				f = 0;
				lastk = ~0u;
				if (f32(r0[3]) > 0.0f || f32(r1[3]) > 0.0f || f32(r2[3]) > 0.0f)
					c = fog_clip_homog(recs, r0, r1, r2, &clip_ctx, clip_out, c);
				continue;
			}
			uint32_t oc = 0;
			int keep = fog_keep(k, r0, r1, r2, &e, &oc);
			if (keep > 0) {
				const uint32_t *a = enc[k], *b = enc[k + 1], *dd = enc[k + 2];
				if (f && (lastk + 1 == k || (!memcmp(wp - 2 * VTX, a, VTX) && !memcmp(wp - VTX, b, VTX)))) {
					memcpy(wp, dd, VTX);
					wp += VTX;
					v += 1;
				} else {
					if (!f && v) {
						uint32_t j = 2 + (v & 1);
						memcpy(wp, wp - VTX, VTX);
						memcpy(wp + VTX, a, VTX);
						memcpy(wp + 2 * VTX, a, VTX);
						wp += VTX * j;
						v += j;
					}
					memcpy(wp, a, VTX);
					memcpy(wp + VTX, b, VTX);
					memcpy(wp + 2 * VTX, dd, VTX);
					wp += TRI;
					v += 3;
				}
				f++;
				F++;
				lastk = k;
			} else if (keep < 0) {
				f = 0;
				lastk = ~0u;
				/* Triangles straddling the near/far Z plane with W > 0 (common on
				 * close-up stage edges in 16:9 WIDE, e.g. Airship left rail) were
				 * dropped whole by fog_keep's ztest; clip them in 4D instead. */
				if (persp_clip && e.ztest && (uint32_t)(uintptr_t)recs == last_xf.recs &&
				    ((enc_f[k] | enc_f[k + 1] | enc_f[k + 2]) & 4u) &&
				    !((enc_f[k] & enc_f[k + 1] & enc_f[k + 2]) & 4u)) {
					c = fog_clip_homog(recs, r0, r1, r2, &clip_ctx, clip_out, c);
				}
			} else {
				c = fog_clip(r0, r1, r2, oc, &clip_ctx, clip_out, c);
			}
		}
		if (c) {   /* its clipped triangles right after it: they end the packet */
			mesh_close(d, wp, F, v, c);
			open = fresh = 0;
		}
	}
	if (open && v)
		mesh_close(d, wp, F, v, 0);
}

/* ---- the triangle lists natively -------------------------------------------------------------
 *
 * A mesh of kind 0x404000 and format 0x8000032 is a list of lone triangles:
 * hdr[1] groups of (u16 count, u16 material) at hdr[2], and at hdr[4] count
 * / 3 records a group of 0x60 bytes, three vertices of x, y, z, w (on the
 * screen already), rgba, u, v and a spare word. FUN_0023e2c8's loop for it
 * (0x23e9a8-0x23ec02) sets each group's texture with FUN_00021880(4, tex),
 * leaves out groups 4 and 5 when FUN_00026158's word is set, and hands the
 * triangles one at a time to FUN_000183f8 ("flpsTri3DTG"). That checks the
 * texture's tbp, gets TEX0 and CLAMP from FUN_00022338, leaves out what
 * FUN_0001867c rejects (there is no clipping), encodes the three vertices as
 * FUN_00018b24 does into its template at 0x29a3ac (one REGLIST tag of NREG
 * 12: PRIM 0x7b, TEX0, CLAMP, then RGBAQ, ST, XYZ2 three times) and chains
 * it with FUN_000224a8. So every triangle is a packet, a pass through the GS
 * emulation's generic parser (mvc2_gs.c does not take that shape) and a draw
 * of its own: about 340 a frame on the heaviest stage, which ran at 33-52 fps
 * on a PS Vita.
 *
 * Here that loop runs natively. The vertices are encoded by fog_prep
 * (FUN_000183f8's operations are FUN_00018b24's: the same three helpers for
 * X, Y and Z, NEON products for S and T), FUN_0001867c's test comes from its
 * bits, and the triangles are written into the DMA buffer as one strip a
 * packet, in today's order, with the mesh path's GIF tags and PRIM 0x7b (the
 * GS emulation draws types 3 and 4 alike, as strips: FUN_0022a68c's
 * `(prim & 7) - 3 < 2`; and the GS state left is today's). Today's lists
 * are strips cut into triangles (each one's first two vertices the last
 * one's last two), so a triangle whose first two vertices are the last two
 * written (in either order) adds only its third (tris_join); any other
 * starts after a stitch of zero-area triangles. Today each triangle is a run
 * of its own, drawn a b c; in the strip every other one is drawn b a c:
 * its winding is swapped, which nothing sees (the game never enables
 * GL_CULL_FACE: not once from the title to a match, counted 2026-11-04; once
 * it does, gles_cull_seen, the lists keep today's order as with trisexact),
 * and its last vertex (GL's provoking one) and its pixels are today's. So the
 * heaviest stage's 344 triangles a frame take 3 packets of about 350
 * vertices, not 344 packets. "trisexact" keeps every triangle's order as
 * today's (an even place stores a b c, an odd one b a c: tris_put), which
 * takes about 4 vertices a triangle, 3 of them zero-area ones that the GL
 * batcher still draws. The
 * packet is closed when TEX0 or CLAMP change, when it could pass DMA_ROOM,
 * before triangles the game's code submits (a texture with no tbp, for which
 * FUN_000183f8 prints and sends nothing; the rest of the mesh once dma_begin
 * fails) and at the mesh's end. A rejected triangle or a failed
 * FUN_00022338 sends nothing today, so the last packet is today's last and
 * no empty packet ends the mesh.
 *
 * "nostagetris" keeps the game's loop; with fpslog, "trisab" flips between
 * the two at every report. With "stagecheck" each list is checked as the
 * mesh path's meshes are (mesh_check), against today's packets, a triangle
 * drawn b a c counting as a b c unless trisexact.
 */
#define K_TRIS 0x404000       /* lone triangles: groups of (count, material) */
#define FMT_TRIS 0x08000032
#define FMT_PLAIN 0x32        /* non-fog strip format (28-byte records, FUN_00023370) */
#define YOFF_FLAG_LINK 0x33fac2c   /* u8 (FUN_000261a8): non-zero adds y-offset in FUN_00023370 */
#define SKIP20_LINK 0x33fac34      /* u32 (FUN_00026178): non-zero skips hdr[7]==20 in K_PLAIN/0x8000032 */
#define TTPL_LINK 0x29a3ac    /* FUN_000183f8's template: PRIM 0x7b, TEX0 +0x28, CLAMP +0x30, the vertices +0x38 */
#define TREC 24               /* words of a triangle's record */
#define TRIS_ROOM (5 * VTX + 8)   /* a triangle with its stitch, and the list's pad */

static int tris_on, tris_exact, nonfog_on;
static uint32_t rt_ttpl, fn_183f8, rt_yoff_flag, rt_skip20, fn_187a8, fn_23370;

/* FUN_000183f8 for record r, with the struct 0x23ea46-0x23eaae builds (a
 * clip triangle's layout: xyzw x3, rgba x3, a zero, uv x3) */
static void tris_game(const uint32_t *r)
{
	uint32_t t[CT / 4];
	memcpy(t, r, 16);
	memcpy(t + 4, r + 8, 16);
	memcpy(t + 8, r + 16, 16);
	t[12] = r[4];
	t[13] = r[12];
	t[14] = r[20];
	t[15] = 0;
	t[16] = r[5];
	t[17] = r[6];
	t[18] = r[13];
	t[19] = r[14];
	t[20] = r[21];
	t[21] = r[22];
	GUEST_CALL(fn_183f8, (uint32_t)(uintptr_t)t);
}

/* Triangle q (a b c, as today's packet draws it) appended to the strip at wp
 * of v vertices, at the cheapest place where the strip stores it in its
 * parity's order (an even place a b c, an odd one b a c: both drawn a b c)
 * and every triangle before it that the new vertices make has two equal
 * vertices. With x y the last two vertices written:
 *   1 vertex   x y are its first two at v's parity: it takes place v - 2;
 *   3          y is its first at v's parity: place v, after (x y y), (y y b);
 *   4          y is one of its first two at the other parity, or x its first
 *              there: place v + 1, after y (or x) once more;
 *   5          else the stitch, y and its first: place v + 2.
 * (Today's lists are strips cut into triangles, each one's first two the
 * last one's last two: about 4 vertices a triangle.) Returns the vertices
 * written, 5 at most. */
static inline uint32_t tris_put(uint8_t *wp, uint32_t v, const uint32_t (*q)[6])
{
	const uint32_t *a = q[0], *b = q[1], *c = q[2];
	if (!v) {
		memcpy(wp, a, VTX);
		memcpy(wp + VTX, b, VTX);
		memcpy(wp + 2 * VTX, c, VTX);
		return 3;
	}
	const uint8_t *x = wp - 2 * VTX, *y = wp - VTX;
	const uint32_t *P = v & 1 ? b : a, *Q = v & 1 ? a : b;    /* its first two at v's parity */
	const uint32_t *P1 = v & 1 ? a : b, *Q1 = v & 1 ? b : a;  /* and at the other */
	if (!memcmp(x, P, VTX) && !memcmp(y, Q, VTX)) {
		memcpy(wp, c, VTX);
		return 1;
	}
	if (!memcmp(y, P, VTX)) {
		memcpy(wp, P, VTX);
		memcpy(wp + VTX, Q, VTX);
		memcpy(wp + 2 * VTX, c, VTX);
		return 3;
	}
	int yy = !memcmp(y, P1, VTX) || !memcmp(y, Q1, VTX);
	if (yy || !memcmp(x, P1, VTX)) {
		memcpy(wp, yy ? (const void *)y : (const void *)P1, VTX);
		memcpy(wp + VTX, P1, VTX);
		memcpy(wp + 2 * VTX, Q1, VTX);
		memcpy(wp + 3 * VTX, c, VTX);
		return 4;
	}
	memcpy(wp, y, VTX);
	memcpy(wp + VTX, P, VTX);
	memcpy(wp + 2 * VTX, P, VTX);
	memcpy(wp + 3 * VTX, Q, VTX);
	memcpy(wp + 4 * VTX, c, VTX);
	return 5;
}

/* tris_put without the parity: the strip's own order. c alone when x y are
 * a b or b a; a b c (or b a c) after the last vertex when that is a (or
 * b); else the stitch y a, then a b c. A triangle may then be drawn b a c:
 * its winding swapped, its last vertex (GL's provoking one) and its pixels
 * the same. Returns the vertices written, 5 at most. */
static inline uint32_t tris_join(uint8_t *wp, uint32_t v, const uint32_t (*q)[6])
{
	const uint32_t *a = q[0], *b = q[1], *c = q[2];
	if (v) {
		const uint8_t *x = wp - 2 * VTX, *y = wp - VTX;
		int ya = !memcmp(y, a, VTX), yb = !ya && !memcmp(y, b, VTX);
		if ((ya && !memcmp(x, b, VTX)) || (yb && !memcmp(x, a, VTX))) {
			memcpy(wp, c, VTX);
			return 1;
		}
		if (ya || yb) {   /* (x y y) and (y y b), or (y y a), have no area */
			memcpy(wp, ya ? a : b, VTX);
			memcpy(wp + VTX, ya ? b : a, VTX);
			memcpy(wp + 2 * VTX, c, VTX);
			return 3;
		}
		memcpy(wp, y, VTX);
		memcpy(wp + VTX, a, VTX);
		memcpy(wp + 2 * VTX, a, VTX);
		memcpy(wp + 3 * VTX, b, VTX);
		memcpy(wp + 4 * VTX, c, VTX);
		return 5;
	}
	memcpy(wp, a, VTX);
	memcpy(wp + VTX, b, VTX);
	memcpy(wp + 2 * VTX, c, VTX);
	return 3;
}

/* FUN_0023e2c8's loop for a triangle list (hdr: kind, groups, the group
 * stream, the format, the records), d from dma_begin at the cursor. */
static void mesh_tris(const uint32_t *hdr, fog_dma *d)
{
	int32_t ng = (int32_t)hdr[1];
	const uint16_t *gp = (const uint16_t *)(uintptr_t)hdr[2];
	const uint32_t *rec = (const uint32_t *)(uintptr_t)hdr[4];
	volatile uint32_t *tw = (volatile uint32_t *)(uintptr_t)rt_texword, *tw0 = (volatile uint32_t *)(uintptr_t)rt_tab0;
	uint32_t *h = d->hdr, skip2 = ld32(rt_skip2), state = ld32(rt_state);   /* FUN_00026158 at 0x23e9bc */
	fog_ctx e = *mesh_ctx();   /* a copy of its own, as mesh_fog's */
	mesh_tex tc[MESH_TEX];
	uint32_t nt = 0;
	h[4] = 1;
	h[5] = 0x34000000;
	h[6] = 0x860;
	h[7] = 0;
	h[8] = 0x7b;
	h[9] = 0;
	h[0xe] = 0;
	h[0xf] = 0;
	h[0x10] = 0;
	h[0x11] = 0x34000000;
	h[0x12] = 0x521;
	h[0x13] = 0;
	int direct = 1, fresh = 1, open = 0, exact = tris_exact || gles_cull_seen();
	uint32_t v = 0, F = 0, q[3][6];
	uint8_t *wp = NULL;
	for (int32_t gi = 0; gi < ng; gi++) {
		uint32_t k = gp[2 * gi] / 3, tex = ld32(rt_mat + gp[2 * gi + 1] * 0x4c + 0x44);
		*tw = tex;   /* FUN_00021880(4, tex) at 0x23ea1c and 0x23eb28 */
		*tw0 = tex;
		const uint32_t *r = rec;
		rec += TREC * k;   /* 0x23eac2, 0x23ebe4: none for a count below 3 */
		if (!k || (skip2 && (gi == 4 || gi == 5)))
			continue;   /* 0x23eb3e */
		mesh_tex *t = direct ? mesh_tex_get(tc, &nt, tex, state) : NULL;
		if (!t || t->ok == 2) {
			if (open && v)
				mesh_close(d, wp, F, v, 0);
			open = fresh = 0;
			for (uint32_t i = 0; i < k; i++, r += TREC)
				tris_game(r);
			continue;
		}
		if (!t->ok)
			continue;   /* FUN_00022338 failed: FUN_000183f8 sends none of them */
		for (uint32_t i = 0; i < k; i++, r += TREC) {
			if (!direct) {
				tris_game(r);
				continue;
			}
			uint32_t fa = fog_prep(q[0], r, r[4], r + 5, &e), fb = fog_prep(q[1], r + 8, r[12], r + 13, &e);
			uint32_t fc = fog_prep(q[2], r + 16, r[20], r + 21, &e);
			if ((fa | fb | fc) & 0x38 ? fog_reject(r, r + 8, r + 16, &e)
			                          : (e.ztest && ((fa | fb | fc) & 4)) || (fa & fb & fc & 3))
				continue;   /* FUN_0001867c */
			if (open && memcmp(h + 0xa, t->w, 16)) {   /* another TEX0 or CLAMP */
				mesh_close(d, wp, F, v, 0);
				open = fresh = 0;
			}
			if (open && (uint32_t)(wp - (uint8_t *)d->pk) + TRIS_ROOM > DMA_ROOM) {
				mesh_close(d, wp, F, v, 0);
				open = fresh = 0;
			}
			if (!open) {
				if (!fresh && dma_begin(d) <= 0) {
					direct = 0;
					tris_game(r);
					continue;
				}
				memcpy(h + 0xa, t->w, 16);
				wp = (uint8_t *)d->pk + 0x50;
				v = F = 0;
				open = 1;
			}
			uint32_t n = exact ? tris_put(wp, v, q) : tris_join(wp, v, q);
			wp += VTX * n;
			v += n;
			F++;
		}
	}
	if (open && v)
		mesh_close(d, wp, F, v, 0);
}

/* Non-fog strips (K_PLAIN + 0x8000032 via FUN_000187a8, 32-byte records;
 * K_PLAIN/K_MAT + 0x32 via FUN_00023370, 28-byte records): encodes vertices
 * with fog_prep and stitches consecutive strips sharing TEX0/CLAMP into one
 * PRIM 0x5c DMA packet per texture instead of one packet per strip. */
static void mesh_strips5c(const uint32_t *hdr, fog_dma *d)
{
	uint32_t kind = hdr[0], fmt = hdr[3];
	int32_t ns = (int32_t)hdr[1];
	const uint16_t *p = (const uint16_t *)(uintptr_t)hdr[2];
	const uint8_t *recs = (const uint8_t *)(uintptr_t)hdr[4];
	volatile uint32_t *tw = (volatile uint32_t *)(uintptr_t)rt_texword, *tw0 = (volatile uint32_t *)(uintptr_t)rt_tab0;
	uint32_t *h = d->hdr, tex = 0;
	uint32_t state = ld32(rt_state);
	if (kind == K_PLAIN) {
		tex = ld32(rt_mat + 0x44);
		*tw = tex;
		*tw0 = tex;
		if (fmt == FMT_TRIS && ld32(rt_skip20) && hdr[7] == 20)
			return;
	}
	if (ns < 1)
		return;
	uint32_t rstride = fmt == FMT_TRIS ? 32u : 28u;
	uint32_t fn_game = fmt == FMT_TRIS ? fn_187a8 : fn_23370;
	fog_ctx e = *mesh_ctx();
	int zcheck = ld32(rt_ztest) != 0 && ld32(rt_flagb) == 0;
	if (e.zmax != 1.0f)
		e.hi = vsetq_lane_f32(1.0f, e.hi, 2);
	mesh_tex tc[MESH_TEX];
	uint32_t nt = 0;
	h[4] = 1;
	h[5] = 0x34000000;
	h[6] = 0x860;
	h[7] = 0;
	h[8] = 0x5c;
	h[9] = 0;
	h[0xe] = 0;
	h[0xf] = 0;
	h[0x10] = 0;
	h[0x11] = 0x34000000;
	h[0x12] = 0x521;
	h[0x13] = 0;
	int direct = 1, fresh = 1, open = 0;
	uint32_t v = 0, F = 0;
	uint8_t *wp = NULL;
	for (int32_t s = 0; s < ns; s++) {
		uint32_t n = p[0] & 0x3fff;
		const uint16_t *idx;
		if (kind == K_PLAIN) {
			idx = p + 1;
			p += 1 + n;
		} else {
			uint32_t mat = p[1];
			idx = p + 2;
			p += 2 + n;
			tex = ld32(rt_mat + mat * 0x4c + 0x44);
			*tw = tex;
			*tw0 = tex;
		}
		mesh_tex *t = n > MAX_N ? NULL : mesh_tex_get(tc, &nt, tex, state);
		if (!t || t->ok == 2 || !direct) {
			if (open && v) {
				mesh_close(d, wp, F, v, 0);
				open = fresh = 0;
			}
			GUEST_CALL(fn_game, (uint32_t)(uintptr_t)recs, (uint32_t)(uintptr_t)idx, n, 1u);
			continue;
		}
		if (!t->ok || n < 3)
			continue;
		if (open && memcmp(h + 0xa, t->w, 16)) {
			if (v) {
				mesh_close(d, wp, F, v, 0);
				open = fresh = 0;
			} else {
				memcpy(h + 0xa, t->w, 16);
			}
		}
		uint32_t run_n = 0;
		for (uint32_t k = 0; k <= n; k++) {
			if (k < n) {
				const uint32_t *rv = (const uint32_t *)(recs + (uint32_t)idx[k] * rstride);
				uint32_t fl = fog_prep(enc[run_n], rv, rv[4], rv + 5, &e);
				int rej = (fl & 3u) || (zcheck && (fl & 4u));
				if (!rej && (fl & 0x38u)) {
					float x = f32(rv[0]), y = f32(rv[1]), z = f32(rv[2]);
					rej = x < 0.0f || x > 4096.0f || y < 0.0f || y > 4096.0f ||
					      (zcheck && (z < 0.0f || z > 1.0f));
				}
				if (!rej) {
					run_n++;
					continue;
				}
			}
			if (run_n >= 3) {
				uint32_t stitch_v = v ? ((v & 1u) ? 3u : 2u) : 0u;
				uint32_t need = stitch_v + run_n;
				if (open && v && ((uint32_t)(wp - (uint8_t *)d->pk) + need * VTX + 8u > DMA_ROOM || v + need > 2048u)) {
					mesh_close(d, wp, F, v, 0);
					open = fresh = 0;
				}
				if (!open) {
					if (!fresh && dma_begin(d) <= 0) {
						direct = 0;
						break;
					}
					memcpy(h + 0xa, t->w, 16);
					wp = (uint8_t *)d->pk + 0x50;
					v = F = 0;
					open = 1;
				}
				if (v) {
					memcpy(wp, wp - VTX, VTX);
					wp += VTX;
					v++;
					if (!(v & 1u)) {
						memcpy(wp, wp - VTX, VTX);
						wp += VTX;
						v++;
					}
					memcpy(wp, enc[0], VTX);
					wp += VTX;
					v++;
				}
				memcpy(wp, enc[0], run_n * VTX);
				wp += run_n * VTX;
				v += run_n;
				F += run_n - 2;
			}
			run_n = 0;
		}
	}
	if (open && v)
		mesh_close(d, wp, F, v, 0);
}

/* a mesh the mesh path takes: its fog strips, non-fog strips, or triangle list */
static void mesh_run(const uint32_t *hdr, fog_dma *d)
{
	if (hdr[0] == K_TRIS)
		mesh_tris(hdr, d);
	else if (hdr[3] == FMT_FOG)
		mesh_fog(hdr, d);
	else
		mesh_strips5c(hdr, d);
}

/* FUN_0023e2c8(hdr): once per mesh, from FUN_0023ff98 (0x240bb2) */
int mesh_hook(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	const uint32_t *hdr = (const uint32_t *)(uintptr_t)r->r[0];
	fog_dma d;
	int tris = hdr[0] == K_TRIS && hdr[3] == FMT_TRIS;
	int nonfog = nonfog_on &&
	             ((hdr[0] == K_PLAIN && (hdr[3] == FMT_TRIS || hdr[3] == FMT_PLAIN)) ||
	              (hdr[0] == K_MAT && hdr[3] == FMT_PLAIN)) &&
	             (hdr[3] == FMT_TRIS || !*(const volatile uint8_t *)(uintptr_t)rt_yoff_flag);
	if (!mesh_on ||
	    (tris ? !tris_on : !nonfog && ((hdr[0] != K_PLAIN && hdr[0] != K_MAT) || hdr[3] != FMT_FOG)) ||
	    *(const volatile uint8_t *)(uintptr_t)rt_gate == 1 || dma_begin(&d) <= 0)
		return SVC_RUN;   /* the game's loop: a packet a strip through fog_hook, or a packet a triangle */
	mesh_run(hdr, &d);
	r->r[0] = 1;   /* as 0x23fcd8; the caller (0x240bb6) does not read it */
	r->r[1] = 0;
	return SVC_ANSWER;
}

/* the code the mesh path stands for: FUN_0023e2c8's kind dispatch, its fog
 * strip loops (0x23f61e-0x23f664, 0x23fb5e-0x23fc06) and exit, FUN_00021880's
 * way to state 4 (0x21880 -> 0x2192a -> 0x2194e -> 0x2197c, the tbh's
 * entry 3) and its stores (0x21b40), FUN_00026158 */
static const struct {
	uint32_t at;
	const char *hex;
} mesh_code_sigs[] = {
	{ 0x23e2d4, "014608680c46b0f5a04f80f2" }, { 0x23e2d6, "08680c46b0f5a04f80f28e80" },
	{ 0x23e3fe, "b0f5003f80f29f80b0f5a04f" }, { 0x23e402, "80f29f80b0f5a04f40f01982" },
	{ 0x23e544, "b0f5043f80f27d80b0f5003f" }, { 0x23e548, "80f27d80b0f5003f40f07681" },
	{ 0x23e646, "43f6ff71c0f24001884200f3" }, { 0x23e652, "e580b0f5043f40f0f28049f6" },
	{ 0x23e65e, "b850c0f2050078440068416c" }, { 0x23e66a, "0420e3f508f9e06843f23101" },
	{ 0x23e674, "3101c0f60001884200f3cf87" }, { 0x23e81e, "44f20001c0f24001884211d0" },
	{ 0x23e82a, "b0f5840f01f02a8041f20001" }, { 0x23e834, "0001c0f24201884201f0a780" },
	{ 0x23f61e, "43f23201c0f60001884240f0" }, { 0x23f62a, "2781606801220128c0f25183" },
	{ 0x23f636, "d4f81080a246a66800253246" }, { 0x23f642, "404632f8024b01356ff39f34" },
	{ 0x23f64e, "2146d9f598fc06eb4401daf8" }, { 0x23f65a, "04008e1c01228542eddb38e3" },
	{ 0x23f98e, "e06843f23201c0f600018842" }, { 0x23f992, "3201c0f60001884200f0e080" },
	{ 0x23fb5e, "a668a246d4f81080e6f5f7fa" }, { 0x23fb6a, "6168012220bb002940f3b180" },
	{ 0x23fb76, "48f69c000025c0f205007844" }, { 0x23fb82, "d0f800b070884c2134880135" },
	{ 0x23fb8e, "00fb01b06ff39f34416c0420" }, { 0x23fb9a, "e1f571fe321d40462146d9f5" },
	{ 0x23fba6, "eef906eb44000122061ddaf8" }, { 0x23fbb2, "04008542e6db8ee00129c0f2" },
	{ 0x23fbbe, "8c8048f652000024c0f20500" }, { 0x23fbca, "7844d0f800b03588022c6ff3" },
	{ 0x23fbd6, "9f350ed070884c2100fb01b0" }, { 0x23fbe2, "416c0420e1f54bfe321d4046" },
	{ 0x23fbee, "2946d9f5c8f9daf8041006eb" }, { 0x23fbfa, "45000134061d01228c42e4db" },
	{ 0x23fbfc, "0134061d01228c42e4db67e0" }, { 0x23fcd8, "10460df5bd6dbde8000df0bd" },
	{ 0x21880, "f0b503af83b00c46a0f11901" }, { 0x21886, "0c46a0f119011f294cd8c4b3" },
	{ 0x21928, "31e3a0f139011f290dd846f6" }, { 0x2194c, "1fe3a0f15901022912d846f6" },
	{ 0x2197c, "5b281ddc411e172900f20383" }, { 0x21988, "dfe811f08c00a2000103da00" },
	{ 0x21b40, "46f61001c0f2270179440968" }, { 0x21b4c, "0c6046f6b601c0f227017944" },
	{ 0x21b58, "096801eb800040f8104c14e2" }, { 0x21f88, "000103f0c7fe012003b0f0bd" },
	{ 0x26158, "44f6c820c0f23d3078444068" }, { 0x2615a, "c820c0f23d30784440687047" },
};

/* the code the triangle list path stands for: FUN_0023e2c8's format test
 * (0x23e84e), all of its loops for the format (0x23e9a8-0x23ec02), all of
 * FUN_000183f8 and FUN_00022334 (bx lr) */
static const struct {
	uint32_t at;
	const char *hex;
} tris_code_sigs[] = {
	{ 0x23e84e, "e0683121c0f60001884200f3" }, { 0x23e85a, "a680a12800f31683222800f0" }, { 0x23e9a8, "3221c0f60001884240f0ad83" },
	{ 0x23e9b4, "a068216903900591e7f5ccfb" }, { 0x23e9c0, "6168002809944ff0010240f0" }, { 0x23e9cc, "86800129c1f28281a7f17406" },
	{ 0x23e9d8, "4ff0000a06f15000079006f1" }, { 0x23e9e4, "4800089006f14000069049f6" }, { 0x23e9f0, "1e2006f12004c0f2050006f1" },
	{ 0x23e9fc, "1008784400680290039b4c22" }, { 0x23ea08, "029903eb8a0033f82a504088" }, { 0x23ea14, "00fb0210416c0420e2f530ff" },
	{ 0x23ea20, "032d51d34af6ab20caf6aa20" }, { 0x23ea2c, "a5fb0010410801294ff0010b" }, { 0x23ea38, "88bf4fea500b059d0beb4b00" },
	{ 0x23ea44, "049095e80f00a7f1740989e8" }, { 0x23ea50, "0f002b6a6a6aa96ae86ac8f8" }, { 0x23ea5c, "0030c8f80420c8f80810c8f8" },
	{ 0x23ea68, "0c002b6c6a6ca96ce86c2360" }, { 0x23ea74, "6260a160e060a969069a6869" }, { 0x23ea80, "c2e90001a96b089a686bc2e9" },
	{ 0x23ea8c, "0001a96d079a686dc2e90001" }, { 0x23ea98, "286947f8440c286b47f8400c" }, { 0x23eaa4, "286d603547f83c0c002047f8" },
	{ 0x23eab0, "380c3046d9f5a0fcbbf1010b" }, { 0x23eabc, "c3d10498059901eb40110591" }, { 0x23eac8, "09980af1010a012240688245" },
	{ 0x23ead4, "96db01f0ffb80129c1f2fc80" }, { 0x23eae0, "0398a7f1740101f1200801f1" }, { 0x23eaec, "100a851c01f15000079001f1" },
	{ 0x23eaf8, "4800089001f14000069049f6" }, { 0x23eb04, "0e11c0f205016ff003007944" }, { 0x23eb10, "09680391064628884c220399" },
	{ 0x23eb1c, "35f8024c00fb0210416c0420" }, { 0x23eb28, "e2f5aafe4af6ab20022ecaf6" }, { 0x23eb34, "aa20a4fb00014fea51005ed3" },
	{ 0x23eb40, "032c52d301284ff0010b88bf" }, { 0x23eb4c, "4fea510b012898bf0120059c" }, { 0x23eb58, "00eb4000049094e80f00a7f1" },
	{ 0x23eb64, "740989e80f00236a626aa16a" }, { 0x23eb70, "e06acaf80030caf80420caf8" }, { 0x23eb7c, "0810caf80c00236c626ca16c" },
	{ 0x23eb88, "e06cc8f80030c8f80420c8f8" }, { 0x23eb94, "0810c8f80c00a169069a6069" }, { 0x23eba0, "c2e90001a16b089a606bc2e9" },
	{ 0x23ebac, "0001a16d079a606dc2e90001" }, { 0x23ebb8, "206947f8440c206b47f8400c" }, { 0x23ebc4, "206d603447f83c0c002047f8" },
	{ 0x23ebd0, "380ca7f17400d9f50ffcbbf1" }, { 0x23ebdc, "010bbed10498059901eb4011" }, { 0x23ebe8, "05910999701c04350122731d" },
	{ 0x23ebf4, "49688b428cdb01f06db800eb" }, { 0x23ec00, "4000eee7a068216904900591" }, { 0x183f8, "f0b503af4df8048d054642f2" },
	{ 0x18404, "1a00c0f228004ff6a8717844" }, { 0x18410, "c0f227017944006809680068" }, { 0x1841c, "82b201eb821131f82e1c51b9" },
	{ 0x18428, "45f6a310c0f22300784401f0" }, { 0x18434, "adfd00205df8048bf0bd41f6" }, { 0x18440, "e271c0f2280141f658787944" },
	{ 0x1844c, "c0f22808f844096808f13002" }, { 0x18458, "0b6808f1280109f06bff0146" }, { 0x18464, "0020002900f0058105f11001" },
	{ 0x18470, "05f12002284600f001f90146" }, { 0x1847c, "0020002940f0f980286b0021" }, { 0x18488, "09f054ffe96800f07f42c3b2" },
	{ 0x18494, "c8f83c1042ea0341c0f30743" }, { 0x184a0, "194300f47f400843c8f83800" }, { 0x184ac, "95ed031a95ed110a95ed102a" },
	{ 0x184b8, "00ff110d02ff111d88ed101a" }, { 0x184c4, "88ed110a286820ef100109f0" }, { 0x184d0, "effe0646686809f0fdfe00ee" },
	{ 0x184dc, "106a01ee100aa868bbff0117" }, { 0x184e8, "bbff000711ee104a10ee106a" }, { 0x184f4, "09f006ff00ee100abbff0007" },
	{ 0x18500, "10ee100a210541ea0611c8f8" }, { 0x1850c, "481044f3c0622101120442ea" }, { 0x18518, "1141320141eae2710843c8f8" },
	{ 0x18524, "4c00686b002109f003ffe969" }, { 0x18530, "00f07f425ffa80f9c8f85410" }, { 0x1853c, "42ea0941c0f3074941ea0901" },
	{ 0x18548, "00f47f400843c8f8500095ed" }, { 0x18554, "071a95ed130a95ed122a00ff" }, { 0x18560, "110d02ff111d88ed161a88ed" },
	{ 0x1856c, "170a286920ef100109f09cfe" }, { 0x18578, "0646686909f0aafe00ee106a" }, { 0x18584, "01ee100aa869bbff0117bbff" },
	{ 0x18590, "000711ee104a10ee106a09f0" }, { 0x1859c, "b3fe00ee100abbff000710ee" }, { 0x185a8, "100a210541ea0611c8f86010" },
	{ 0x185b4, "44f3c0622101120442ea1141" }, { 0x185c0, "320141eae2710843c8f86400" }, { 0x185cc, "a86b002109f0b0fee96a00f0" },
	{ 0x185d8, "7f42c3b2c8f86c1042ea0341" }, { 0x185e4, "c0f30743194300f47f400843" }, { 0x185f0, "c8f8680095ed0b1a95ed150a" },
	{ 0x185fc, "95ed142a00ff110d02ff111d" }, { 0x18608, "88ed1c1a88ed1d0a286a20ef" }, { 0x18614, "100109f04bfe0646686a09f0" },
	{ 0x18620, "59fe00ee106a01ee100aa86a" }, { 0x1862c, "bbff0117bbff000711ee106a" }, { 0x18638, "10ee104a09f062fe00ee100a" },
	{ 0x18644, "bbff000710ee100a310541ea" }, { 0x18650, "0411c8f8781046f3c0623101" }, { 0x1865c, "120442ea1141220141eae271" },
	{ 0x18668, "0843c8f87c00404609f01aff" }, { 0x18674, "01205df8048bf0bdf0b503af" }, { 0x22334, "704700bff0b503af2de9000d" },
};

/* the code the native strip submitter stands for, and the helpers it calls */
static const struct {
	uint32_t at;
	const char *hex;
} fog_code_sigs[] = {
	{ 0x18f84, "f0b503af2de9000dadf5325d" }, { 0x18b24, "f0b503af2de9000d06469846" },
	{ 0x18d74, "f0b503af2de9000d06469046" }, { 0x1867c, "f0b503af14460d46064648f0" },
	{ 0x187a0, "ae47813f00008045f0b503af" },   /* its literals 1.01 and 4096 */
	{ 0x12dc0, "8c46d0ed002adced004a90ed" }, { 0x12f30, "f0b503af2de9000d2ded068b" },
	{ 0x222b0, "46f2e00100ee100ac0f22701" }, { 0x222d4, "46f2bc0100ee100ac0f22701" },
	{ 0x22304, "bfee001a46f28401beee000a" }, { 0x22338, "f0b503af2de9000d81b08e46" },
	{ 0x224a8, "f0b503af4df8048d044603f0" }, { 0x26200, "44f62020c0f23d3078444078" },
	{ 0x19374, "a8aaaa3f4ff4b0512aaa00fb" },   /* the box's 1.3333333 */
};

/* the code the direct path stands for: FUN_0002571c (the allocator),
 * FUN_00025d1c (the append) and its handle lookup 0x2565c -> FUN_00019a7c ->
 * FUN_000199c8 */
static const struct {
	uint32_t at;
	const char *hex;
} dma_code_sigs[] = {
	{ 0x2571c, "b0b50a46014642f6704002af" }, { 0x25d1c, "f0b503af2de9000d834642f2" },
	{ 0x2565c, "f4f70eba90b501af4ff48010" }, { 0x19a7c, "014640f6ae10c0f228007844" },
	{ 0x199c8, "0a460146d1f80090531e0020" },
};

/* Dynamic VU1 vertex morph sync (FUN_00209c18):
 * The PS2 game's dynamic stage/menu vertex animators (Carnival clown laughing
 * face via STG03.DAT at 0x198068, Stage 7 aurora borealis at 0x19c9e8, waving
 * sails/banners/water across 17 callbacks) patch the PS2 VIF/VU1 DMA packet
 * buffer at slot+0x1c and flush via FUN_00209c18(m). The iOS port replaced VU1
 * with CPU transforms reading the 36/28/40-byte source vertices at slot+0x14,
 * leaving those animations writing into a dead buffer. Copy the updated
 * attributes back from slot+0x1c into slot+0x14 using m's own map/offset tables. */
#define SLOTS_LINK 0x51d4b0
static uint32_t rt_slots;

static inline uint32_t handle_ptr(uint32_t h)
{
	const uint32_t *tbl = (const uint32_t *)(uintptr_t)rt_htab;
	if (h == 0 || (int32_t)(h - 1) < 0 || (int32_t)(h - 1) >= (int32_t)tbl[0])
		return 0;
	return ld32(tbl[2] + (h - 1) * 16);
}

static inline uint32_t f_to_u8(float f)
{
	int32_t v = (int32_t)(f + 0.5f);
	if (v < 0)
		return 0;
	if (v > 255)
		return 255;
	return (uint32_t)v;
}

static int morph_sync_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)user;
	const uint32_t *m = (const uint32_t *)(uintptr_t)r->r[0];
	if (!m)
		return SVC_RUN;
	uint32_t slot = m[0];
	if (slot == 0 || slot > 1024u)
		return SVC_RUN;
	uint32_t flags = m[1];
	if (!(flags & 0xfu))
		return SVC_RUN;
	uint32_t map_p = handle_ptr(m[2]);
	uint32_t off_p = handle_ptr(m[3]);
	if (!map_p || !off_p)
		return SVC_RUN;
	uint32_t s_addr = rt_slots + (slot - 1u) * 0x170u;
	uint32_t cpu_p = handle_ptr(ld32(s_addr + 0x14u));
	uint32_t vu1_p = handle_ptr(ld32(s_addr + 0x1cu));
	if (!cpu_p || !vu1_p)
		return SVC_RUN;
	const uint32_t *hdr = (const uint32_t *)(uintptr_t)cpu_p;
	uint32_t fmt = hdr[3], nverts = hdr[5], strip_bytes = hdr[7];
	uint32_t stride = (fmt == 0x35u) ? 36u : (fmt == 0x25u) ? 28u : (fmt == 0x235u) ? 40u : 0u;
	if (!stride || !nverts || nverts > 65535u)
		return SVC_RUN;
	uint32_t m_nverts = m[5];
	if (m_nverts && m_nverts < nverts)
		nverts = m_nverts;
	uint8_t *cv = (uint8_t *)(uintptr_t)(cpu_p + 0x30u + ((strip_bytes + 15u) & ~15u));
	const uint16_t *map = (const uint16_t *)(uintptr_t)map_p;
	const uint16_t *off = (const uint16_t *)(uintptr_t)off_p;
	float rgb_mul = (fmt == 0x25u) ? 1.0f : 2.0f;
	for (uint32_t i = 0; i < nverts; i++) {
		uint16_t start = map[2u * i], cnt = map[2u * i + 1u];
		if (start == 0xffffu && cnt == 0xffffu)
			break;
		if (!cnt)
			continue;
		const uint32_t *vp = (const uint32_t *)(uintptr_t)(vu1_p + off[start]);
		uint32_t *dv = (uint32_t *)(cv + i * stride);
		if (flags & 1u) {
			dv[0] = vp[0];
			dv[1] = vp[1];
			dv[2] = vp[2];
			vp += 4;
		}
		if (flags & 2u) {
			dv[3] = vp[0];
			dv[4] = vp[1];
			dv[5] = vp[2];
			vp += 4;
		}
		if (flags & 4u) {
			uint32_t cr = f_to_u8(f32(vp[0]) * rgb_mul);
			uint32_t cg = f_to_u8(f32(vp[1]) * rgb_mul);
			uint32_t cb = f_to_u8(f32(vp[2]) * rgb_mul);
			uint32_t ca = f_to_u8(f32(vp[3]) * 2.0f);
			dv[6] = (ca << 24) | (cr << 16) | (cg << 8) | cb;
			vp += 4;
		}
		if ((flags & 8u) && stride >= 36u) {
			dv[7] = vp[0];
			dv[8] = vp[1];
		}
	}
	return SVC_RUN;
}

SVC_HOOK_CODE(h_209c18, "\tpush\t{r4, r7, lr}\n\tmovw\tr1, #0xe7b2\n\tmov\tr4, r0\n");
svc_hook h_209c18 = {
	.addr = 0x209c18, .nreloc = 8, .name = "stage:morphSync", .before = morph_sync_before,
	.entry = h_209c18_entry, .tramp_fn = h_209c18_tramp, .nolock = 1,
};

void mvc2_stage_install(void)
{
	aurora_on = !svc_switch_file("noaurorafix");
	stagefog_on = !svc_switch_file("nofogfx");
	tlog("stage: 3d fog: %s", stagefog_on ? "on" : "off");
	rt_t1 = svc_rt(T1_LINK);
	rt_t2 = svc_rt(T2_LINK);
	rt_gsv = svc_rt(GSV_LINK);
	rt_texword = svc_rt(TEXWORD_LINK);
	rt_state = svc_rt(RSTATE_LINK);
	rt_textab = svc_rt(TEXTAB_LINK);
	rt_textab_ptr = svc_rt(0x2983c0);
	rt_cluttab_ptr = svc_rt(0x2983a4);
	rt_view = svc_rt(VIEW_LINK);
	rt_ztest = svc_rt(ZTEST_LINK);
	rt_zmode = svc_rt(ZMODE_LINK);
	rt_gate = svc_rt(GATE_LINK);
	rt_chan = svc_rt(CHAN_LINK);
	rt_htab = svc_rt(HTAB_LINK);
	rt_prio = svc_rt(PRIO_LINK);
	rt_ring = svc_rt(RING_LINK);
	rt_flagb = svc_rt(FLAG_B);
	rt_mat = svc_rt(MAT_LINK);
	rt_tab0 = svc_rt(TAB0_LINK);
	rt_skip2 = svc_rt(SKIP2_LINK);
	rt_slots = svc_rt(SLOTS_LINK);
	if (!svc_switch_file("nomorphsync")) {
		if (svc_code_matches(0x209c18, "90b54ef2b2710446c0f20801") &&
		    ld32(svc_rt(0x2983dc)) == rt_slots && svc_hook_install(&h_209c18) == 0)
			tlog("stage: vu1 morph sync: on");
		else
			tlog("stage: vu1 morph sync: FUN_00209c18 mismatch");
	}
	fn_22338 = svc_rt(0x22338) | 1;
	fn_12f30 = svc_rt(0x12f30) | 1;
	fn_224a8 = svc_rt(0x224a8) | 1;

	if (svc_switch_file("nostagexform"))
		tlog("stage: nostagexform: game xform");
	else if (!svc_code_matches(0x11634, "f0b503af2de9000d2ded068b"))
		tlog("stage: FUN_00011634 mismatch: game xform");
	else if (svc_hook_install(&h_11634) == 0) {
		xform4_on = !svc_switch_file("nostagexform4");
		tlog("stage: xform native%s", xform4_on ? " x4" : " x1 (nostagexform4)");
	}

	int nomerge = svc_switch_file("nostagemerge"), nofog = svc_switch_file("nostagefog");
	if (nofog) {
		tlog("stage: nostagefog: game strips");
	} else {
		for (unsigned i = 0; i < sizeof(fog_code_sigs) / sizeof(fog_code_sigs[0]); i++)
			if (!svc_code_matches(fog_code_sigs[i].at, fog_code_sigs[i].hex)) {
				tlog("stage: 0x%x mismatch: game strips", (unsigned)fog_code_sigs[i].at);
				nofog = 1;
				break;
			}
	}
	if (!nofog && !svc_switch_file("nodmadirect")) {
		dma_on = 1;
		for (unsigned i = 0; i < sizeof(dma_code_sigs) / sizeof(dma_code_sigs[0]); i++)
			if (!svc_code_matches(dma_code_sigs[i].at, dma_code_sigs[i].hex)) {
				tlog("stage: 0x%x mismatch: strips via T1/FUN_000224a8",
				     (unsigned)dma_code_sigs[i].at);
				dma_on = 0;
				break;
			}
	}
	if (!svc_code_matches(0x224a8, "f0b503af4df8048d044603f0")) {
		tlog("stage: FUN_000224a8 mismatch: strips as triangles");
		nomerge = nofog = 1;
	} else if (!nomerge && svc_hook_install(&h_224a8) != 0) {
		nomerge = 1;
	}
	merge_on = !nomerge;
	persp_clip = !svc_switch_file("noperspective");
	guard_on = !svc_switch_file("noguardband");
	tlog("stage: clip %s, perspective %s", guard_on ? "guardband" : "screen", persp_clip ? "on" : "off");

	if (!nofog && svc_code_matches(0x18f84, fog_code_sigs[0].hex) && svc_hook_install(&h_18f84) == 0) {
		fog_on = 1;
		tlog("stage: fog strips native");
	}
	dma_on = dma_on && fog_on;
	if (dma_on)
		tlog("stage: strip packets direct DMA, native chain");
	else if (fog_on)
		tlog("stage: strip packets via T1/FUN_000224a8");

	if (svc_switch_file("nostagemesh")) {
		tlog("stage: nostagemesh: 1 packet/strip");
	} else if (fog_on && dma_on && merge_on) {
		mesh_on = 1;
		if (!svc_code_matches(0x23e2c8, "f0b503af2de9000dadf5bd6d")) {
			tlog("stage: FUN_0023e2c8 mismatch: 1 packet/strip");
			mesh_on = 0;
		}
		for (unsigned i = 0; mesh_on && i < sizeof(mesh_code_sigs) / sizeof(mesh_code_sigs[0]); i++)
			if (!svc_code_matches(mesh_code_sigs[i].at, mesh_code_sigs[i].hex)) {
				tlog("stage: 0x%x mismatch: 1 packet/strip", (unsigned)mesh_code_sigs[i].at);
				mesh_on = 0;
			}
		if (mesh_on && (ld32(svc_rt(0x298420)) != rt_mat || ld32(svc_rt(0x29835c)) != rt_texword ||
		                ld32(svc_rt(0x298410)) != rt_tab0)) {
			tlog("stage: slots 0x298420, 0x29835c, 0x298410 != materials, 0x68bc70, 0x5899cc: "
			     "1 packet/strip");
			mesh_on = 0;
		}
		if (mesh_on && svc_hook_install(&h_23e2c8) != 0)
			mesh_on = 0;
		if (mesh_on)
			tlog("stage: mesh strips stitched");
	}

	rt_ttpl = svc_rt(TTPL_LINK);
	fn_183f8 = svc_rt(0x183f8) | 1;
	rt_yoff_flag = svc_rt(YOFF_FLAG_LINK);
	rt_skip20 = svc_rt(SKIP20_LINK);
	fn_187a8 = svc_rt(0x187a8) | 1;
	fn_23370 = svc_rt(0x23370) | 1;
	if (mesh_on && svc_switch_file("nostagenonfog")) {
		tlog("stage: nostagenonfog: 1 packet/non-fog strip");
	} else if (mesh_on && svc_code_matches(0x187a8, "f0b503af2de9000d2ded028b") &&
	           svc_code_matches(0x23370, "f0b503af2de9000d2ded028b")) {
		nonfog_on = 1;
		int nxf = 0;
		if (xform4_on) {
			if (svc_code_matches(0x107a0, "f0b503af2de9000d2ded048b") && svc_hook_install(&h_107a0) == 0)
				nxf++;
			if (svc_code_matches(0x6724, "f0b503af2de9000d98b00446") && svc_hook_install(&h_6724) == 0)
				nxf++;
			if (svc_code_matches(0x10538, "f0b503af2de9000d2ded048b") && svc_hook_install(&h_10538) == 0)
				nxf++;
		}
		tlog("stage: non-fog strips (0x8000032/0x32): 1 packet/texture; %d/3 non-fog xform x4 hooks", nxf);
	}
	if (mesh_on && svc_switch_file("nostagetris")) {
		tlog("stage: nostagetris: 1 packet/tri");
	} else if (mesh_on) {
		static const uint32_t tags[6] = { 0x8001, 0xc4000000, 0x21521860, 0x5215, 0x7b, 0 };
		const uint32_t *tt = (const uint32_t *)(uintptr_t)rt_ttpl;
		tris_on = 1;
		for (unsigned i = 0; tris_on && i < sizeof(tris_code_sigs) / sizeof(tris_code_sigs[0]); i++)
			if (!svc_code_matches(tris_code_sigs[i].at, tris_code_sigs[i].hex)) {
				tlog("stage: 0x%x mismatch: 1 packet/tri",
				     (unsigned)tris_code_sigs[i].at);
				tris_on = 0;
			}
		if (tris_on && ((tt[0] & 0x7fffffffu) != 0x70000007 || memcmp(tt + 4, tags, sizeof(tags)) ||
		                ld32(rt_ttpl + 0x80) != rt_texword || ld32(rt_ttpl + 0x84) != rt_state ||
		                ld32(svc_rt(0x2983c0)) != rt_textab)) {
			tlog("stage: FUN_000183f8 template/slots mismatch: "
			     "1 packet/tri");
			tris_on = 0;
		}
		tris_exact = svc_switch_file("trisexact");
		if (tris_on)
			tlog("stage: tri lists as strips, 1 packet/texture, %s",
			     tris_exact ? "today's order (trisexact)" : "strip order");
	}
}
