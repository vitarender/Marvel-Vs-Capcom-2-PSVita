/* Batched 4-vertex stage geometry transform. */
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>

#include "services.h"

int stage_xform4(const uint32_t *p, int flag_b);

#define REC 0x24 /* output record: x, y, z, w, rgba, u, v, fog, clip code */
#define SRC 0x24 /* input vertex: xyz, normal, rgba, u, v */

/* the per-mesh block of constants, one vector each, mostly in the order
 * the group loads them */
enum {
	K_MW = 0,   /* M3 M7 M11 M15: the matrix's columns */
	K_MX = 4,   /* M0 M4 M8 M12 */
	K_MY = 8,   /* M1 M5 M9 M13 */
	K_MZ = 12,  /* M2 M6 M10 M14 */
	K_TU = 16,  /* T0 T4 T8*0 T12: the texture matrix's */
	K_TV = 20,  /* T1 T5 T9*0 T13 */
	K_VX = 24,  /* V0 V4 V8 V12: the viewport's */
	K_VY = 28,  /* V1 V5 V9 V13 */
	K_VZ = 32,  /* V2 V6 V10 V14 */
	K_MAT = 36, /* the material colour, in every word */
	K_FN = 40,  /* far, near, 1000, 0.001 (0x3a83126f) */
	K_INV = 44, /* 1 / (far - near), in every lane */
	K_N = 48
};

/* the constants kept through the loop (vmov immediates, so the compiler
 * makes them again rather than spill them) */
typedef struct {
	float32x4_t one, mone;
	uint16x8_t one16;
} x4_const;

static inline int x4_denormal(uint32_t u)
{
	return !(u & 0x7f800000) && (u & 0x7fffff);
}

static inline float32x4_t x4_bic(float32x4_t v, uint32x4_t m)
{
	return vreinterpretq_f32_u32(vbicq_u32(vreinterpretq_u32_f32(v), m));
}

/* ((a0 k[0] + a1 k[1]) + a2 k[2]) + a3 k[3], the products by-scalar from the
 * vector k (lanes 0 1 of its low half, 0 1 of its high half) */
#define X4_ROW(a0, a1, a2, a3, k)                                                     \
	vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32((a0), vget_low_f32(k), 0), \
	                                             (a1), vget_low_f32(k), 1),             \
	                              (a2), vget_high_f32(k), 0),                           \
	               (a3), vget_high_f32(k), 1)

/* FUN_00015a44's element of A*B, ((A[i][0] B[0][j] + A[i][1] B[1][j]) +
 * A[i][2] B[2][j]) + A[i][3] B[3][j], as column j of the product: lane i of
 * a[k] is A[i][k], and B[k][j] is lane j of B's row k */
#define X4_COL(a, h, l, b0, b1, b2, b3)                                                         \
	vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(vmulq_lane_f32((a)[0], h(b0), l), (a)[1], h(b1), l), \
	                              (a)[2], h(b2), l),                                                \
	               (a)[3], h(b3), l)

static inline void x4_cols(float32x4_t o[4], const float32x4_t a[4], const float *b)
{
	const float32x4_t b0 = vld1q_f32(b), b1 = vld1q_f32(b + 4), b2 = vld1q_f32(b + 8), b3 = vld1q_f32(b + 12);
	o[0] = X4_COL(a, vget_low_f32, 0, b0, b1, b2, b3);
	o[1] = X4_COL(a, vget_low_f32, 1, b0, b1, b2, b3);
	o[2] = X4_COL(a, vget_high_f32, 0, b0, b1, b2, b3);
	o[3] = X4_COL(a, vget_high_f32, 1, b0, b1, b2, b3);
}

/* lane 0, 1, 2 or 3 of 1 / W by VFP's vdiv: the quotients in q6 (s24-s27,
 * 1.0 before), W in q7 (s28-s31) */
#define X4_DIV0(r, w) __asm__ volatile("vdiv.f32 s24, s24, s28" : "+w"(r) : "w"(w))
#define X4_DIV1(r, w) __asm__ volatile("vdiv.f32 s25, s25, s29" : "+w"(r) : "w"(w))
#define X4_DIV2(r, w) __asm__ volatile("vdiv.f32 s26, s26, s30" : "+w"(r) : "w"(w))
#define X4_DIV3(r, w) __asm__ volatile("vdiv.f32 s27, s27, s31" : "+w"(r) : "w"(w))

/* Four vertices from *ps into four records at *po; both pointers move on by
 * four. kp is the constant block, made opaque to the compiler each time so
 * that its loads stay at their phase instead of being hoisted out of the
 * loop and spilled. */
static inline __attribute__((always_inline)) void x4_group(const uint8_t **ps, uint8_t **po, const float *kp,
                                                           const x4_const c, int flag_b)
{
	const uint8_t *s = *ps;
	uint8_t *o = *po;
	__asm__ volatile("" : "+r"(kp));
	kp = (const float *)__builtin_assume_aligned(kp, 16);

	float32x4_t qx, qy, qz, qu, qv;
	uint8x16_t c8;
	{
		register float32x4_t lx asm("q8"), ly asm("q9"), lz asm("q10");
		register float32x4_t lc asm("q11"), lu asm("q12"), lv asm("q13");
		__asm__ volatile(
			"vld3.32 {d16[0], d18[0], d20[0]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d22[0], d24[0], d26[0]}, [%[s]]!\n\t"
			"vld3.32 {d16[1], d18[1], d20[1]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d22[1], d24[1], d26[1]}, [%[s]]!\n\t"
			"vld3.32 {d17[0], d19[0], d21[0]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d23[0], d25[0], d27[0]}, [%[s]]!\n\t"
			"vld3.32 {d17[1], d19[1], d21[1]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d23[1], d25[1], d27[1]}, [%[s]]!"
			: "=w"(lx), "=w"(ly), "=w"(lz), "=w"(lc), "=w"(lu), "=w"(lv), [s] "+r"(s)
			: [k24] "r"(24)
			: "memory");
		qx = lx;
		qy = ly;
		qz = lz;
		c8 = vreinterpretq_u8_f32(lc);
		qu = lu;
		qv = lv;
	}

	/* FUN_00016654: W first, for the divides; X while W's chain runs */
	float32x4_t k = vld1q_f32(kp + K_MW);
	const float32x4_t W = X4_ROW(qx, qy, qz, c.one, k);
	k = vld1q_f32(kp + K_MX);
	const float32x4_t X = X4_ROW(qx, qy, qz, c.one, k);
	register float32x4_t rq asm("q6") = c.one;
	register float32x4_t wq asm("q7") = W;
	X4_DIV0(rq, wq);

	/* Y and Z together, then U and V (FUN_000165a4 on {u, v, +0}:
	 * ((T0 u + T4 v) + T8*0) + T12), so each pair's chains interleave */
	k = vld1q_f32(kp + K_MY);
	const float32x4_t k2 = vld1q_f32(kp + K_MZ);
	const float32x4_t Y = X4_ROW(qx, qy, qz, c.one, k);
	const float32x4_t Z = X4_ROW(qx, qy, qz, c.one, k2);
	X4_DIV1(rq, wq);

	k = vld1q_f32(kp + K_TU);
	const float32x4_t k3 = vld1q_f32(kp + K_TV);
	const float32x4_t U = X4_ROW(qu, qv, c.one, c.one, k);
	const float32x4_t V = X4_ROW(qu, qv, c.one, c.one, k3);
	X4_DIV2(rq, wq);

	/* the material colour, floor(v * m / 255) per byte; W == 0 */
	const uint8x16_t mat = vreinterpretq_u8_f32(vld1q_f32(kp + K_MAT));
	uint16x8_t pl = vmull_u8(vget_low_u8(c8), vget_low_u8(mat));
	uint16x8_t ph = vmull_u8(vget_high_u8(c8), vget_high_u8(mat));
	pl = vsraq_n_u16(pl, pl, 8);
	ph = vsraq_n_u16(ph, ph, 8);
	/* (p + 1) >> 8 by vadd and vshrn, not vaddhn: the sum stays below 65,536
	 * (65,279 + 1), so it is the same; Vita3K's vaddhn returns the operand
	 * unchanged, which made stagecheck useless there */
	const float32x4_t rgba = vreinterpretq_f32_u8(vcombine_u8(vshrn_n_u16(vaddq_u16(pl, c.one16), 8),
	                                                          vshrn_n_u16(vaddq_u16(ph, c.one16), 8)));
	const uint32x4_t w0 = vceqq_f32(W, vdupq_n_f32(0.0f));
	const float32x4_t w = x4_bic(W, w0);   /* integer +0 for W == 0 */
	X4_DIV3(rq, wq);

	/* the fog: (far - w) / (far - near); 1.0 when near > w; +0 when far < w */
	k = vld1q_f32(kp + K_FN);
	const float32x4_t far = vdupq_lane_f32(vget_low_f32(k), 0), near = vdupq_lane_f32(vget_low_f32(k), 1);
	float32x4_t fog = vmulq_f32(vsubq_f32(far, w), vld1q_f32(kp + K_INV));
	fog = vbslq_f32(vcgtq_f32(near, w), c.one, fog);
	fog = x4_bic(fog, vcgtq_f32(w, far));
	/* near the plane: f = (1000 - W) * 0.001 (or FLAG_B: W < 0.1 ? y = -70) */
	float32x4_t f, km70;
	uint32x4_t wnear, wlt;
	if (!flag_b) {
		const float32x4_t k1000 = vdupq_lane_f32(vget_high_f32(k), 0);
		f = vmulq_lane_f32(vsubq_f32(k1000, W), vget_high_f32(k), 1);
		wnear = vcltq_f32(W, k1000);
	} else {
		const float32x4_t k01 = vdupq_lane_f32(vget_high_f32(k), 0);
		km70 = vdupq_lane_f32(vget_high_f32(k), 1);
		wlt = vcltq_f32(W, k01);
	}
	{
		/* rgba u v fog at +0x10 of the four records */
		register float32x4_t r0 asm("q8") = rgba, r1 asm("q9") = U, r2 asm("q10") = V, r3 asm("q11") = fog;
		uint8_t *q = o + 16;
		__asm__ volatile(
			"vst4.32 {d16[0], d18[0], d20[0], d22[0]}, [%[q]], %[k36]\n\t"
			"vst4.32 {d16[1], d18[1], d20[1], d22[1]}, [%[q]], %[k36]\n\t"
			"vst4.32 {d17[0], d19[0], d21[0], d23[0]}, [%[q]], %[k36]\n\t"
			"vst4.32 {d17[1], d19[1], d21[1], d23[1]}, [%[q]]"
			: [q] "+r"(q)
			: "w"(r0), "w"(r1), "w"(r2), "w"(r3), [k36] "r"(REC)
			: "memory");
	}

	/* z' = Z r; near the plane x' = X f and y' = Y f, else X r and Y r;
	 * W == 0 gives +0 (or FLAG_B: W == 0 -> (0, -70, 0, 0), W < 0.1 -> y = -70) */
	const float32x4_t R = rq;
	float32x4_t z = vmulq_f32(Z, R);
	float32x4_t x = vmulq_f32(X, R);
	float32x4_t y = vmulq_f32(Y, R);
	if (!flag_b) {
		const float32x4_t xf = vmulq_f32(X, f), yf = vmulq_f32(Y, f);
		const uint32x4_t usef = vandq_u32(vcgeq_f32(z, c.one), wnear);
		x = x4_bic(vbslq_f32(usef, xf, x), w0);
		y = x4_bic(vbslq_f32(usef, yf, y), w0);
		z = x4_bic(z, w0);
	} else {
		x = x4_bic(x, w0);
		y = vbslq_f32(wlt, km70, y);
		z = x4_bic(z, w0);
	}

	/* FUN_00012d48 with limit 1: x < -1 1, x > 1 2, y 4 and 8, z 0x10 and
	 * 0x20. Each vsri keeps the bits above it and puts the next mask
	 * below; the top six bits are then the code. */
	uint32x4_t code = vcgtq_f32(z, c.one);
	code = vsriq_n_u32(code, vcltq_f32(z, c.mone), 1);
	code = vsriq_n_u32(code, vcgtq_f32(y, c.one), 2);
	code = vsriq_n_u32(code, vcltq_f32(y, c.mone), 3);
	code = vsriq_n_u32(code, vcgtq_f32(x, c.one), 4);
	code = vsriq_n_u32(code, vcltq_f32(x, c.mone), 5);
	code = vshrq_n_u32(code, 26);

	/* FUN_000163e4: ((V0 x' + V4 y') + V8 z') + V12 * 1, and so on */
	k = vld1q_f32(kp + K_VX);
	const float32x4_t sx = X4_ROW(x, y, z, c.one, k);
	k = vld1q_f32(kp + K_VY);
	const float32x4_t sy = X4_ROW(x, y, z, c.one, k);
	k = vld1q_f32(kp + K_VZ);
	const float32x4_t sz = X4_ROW(x, y, z, c.one, k);
	{
		/* x y z w at +0 and the clip code at +0x20 of the four records */
		register float32x4_t r0 asm("q8") = sx, r1 asm("q9") = sy, r2 asm("q10") = sz, r3 asm("q11") = w;
		uint8_t *q = o + 32;
		__asm__ volatile(
			"vst4.32 {d16[0], d18[0], d20[0], d22[0]}, [%[o]], %[k36]\n\t"
			"vst1.32 {%e[c][0]}, [%[q]], %[k36]\n\t"
			"vst4.32 {d16[1], d18[1], d20[1], d22[1]}, [%[o]], %[k36]\n\t"
			"vst1.32 {%e[c][1]}, [%[q]], %[k36]\n\t"
			"vst4.32 {d17[0], d19[0], d21[0], d23[0]}, [%[o]], %[k36]\n\t"
			"vst1.32 {%f[c][0]}, [%[q]], %[k36]\n\t"
			"vst4.32 {d17[1], d19[1], d21[1], d23[1]}, [%[o]], %[k36]\n\t"
			"vst1.32 {%f[c][1]}, [%[q]]"
			: [o] "+r"(o), [q] "+r"(q)
			: "w"(r0), "w"(r1), "w"(r2), "w"(r3), [c] "w"(code), [k36] "r"(REC)
			: "memory");
	}
	*ps = s;
	*po = o;
}

/* FUN_00011634 for p as the hook gets it (p[0] desc, p[1] world with the
 * texture matrix at +0x40, p[2] view, p[3] projection, p[4] viewport, p[7]
 * the output, p[10] the material colour, p[11] / p[12] fog near / far):
 * 1 when the mesh was written, 0 (nothing written) when near or far is a
 * denormal, for xform_fog's scalar loop. */
int stage_xform4(const uint32_t *p, int flag_b)
{
	const uint32_t *desc = (const uint32_t *)(uintptr_t)p[0];
	uint8_t *out = (uint8_t *)(uintptr_t)p[7];
	int n = (int)desc[5];
	if (n >= 1) {
		if (x4_denormal(p[11]) || x4_denormal(p[12]))
			return 0;
		const uint8_t *s = (const uint8_t *)(uintptr_t)desc[4];
		__builtin_prefetch(s);   /* the lines before the loop's first prefetch */
		__builtin_prefetch(s + 32);
		__builtin_prefetch(s + 64);
		__builtin_prefetch(s + 96);
		__builtin_prefetch(s + 128);
		__builtin_prefetch(s + 160);
		__builtin_prefetch(s + 192);
		__builtin_prefetch(s + 224);
		__builtin_prefetch(s + 256);

		/* M = (world * view) * projection, FUN_00015a44 then FUN_00015208,
		 * as columns: the world matrix's from vld4 */
		const float *world = (const float *)(uintptr_t)p[1];
		const float32x4x4_t wc = vld4q_f32(world);
		float32x4_t wv[4], m[4];
		x4_cols(wv, wc.val, (const float *)(uintptr_t)p[2]);
		x4_cols(m, wv, (const float *)(uintptr_t)p[3]);

		float kb[K_N] __attribute__((aligned(16)));
		vst1q_f32(kb + K_MX, m[0]);
		vst1q_f32(kb + K_MY, m[1]);
		vst1q_f32(kb + K_MZ, m[2]);
		vst1q_f32(kb + K_MW, m[3]);
		const float32x4x4_t vc = vld4q_f32((const float *)(uintptr_t)p[4]);   /* the viewport's columns */
		vst1q_f32(kb + K_VX, vc.val[0]);
		vst1q_f32(kb + K_VY, vc.val[1]);
		vst1q_f32(kb + K_VZ, vc.val[2]);
		const float *tm = world + 16;   /* p[1] + 0x40 */
		const float32x2_t k89 = vmul_n_f32(vld1_f32(tm + 8), 0.0f);   /* T[8+j] * c, c = +0 */
		const float32x2x2_t t0 = vtrn_f32(vld1_f32(tm), vld1_f32(tm + 4));   /* {T0, T4}, {T1, T5} */
		const float32x2x2_t t1 = vtrn_f32(k89, vld1_f32(tm + 12));           /* {k8, T12}, {k9, T13} */
		vst1q_f32(kb + K_TU, vcombine_f32(t0.val[0], t1.val[0]));
		vst1q_f32(kb + K_TV, vcombine_f32(t0.val[1], t1.val[1]));

		vst1q_u32((uint32_t *)(kb + K_MAT), vld1q_dup_u32(&p[10]));
		{
			/* far, near, (1000, 0.001) or FLAG_B (0.1f, -70.0f); 1 / (far - near) */
			const uint32_t fn[4] = { p[12], p[11],
			                         flag_b ? 0x3dcccccd : 0x447a0000,
			                         flag_b ? 0xc28c0000 : 0x3a83126f };
			const float32x4_t k = vreinterpretq_f32_u32(vld1q_u32(fn));
			vst1q_f32(kb + K_FN, k);
			register float32x2_t q asm("d0") = vdup_n_f32(1.0f);
			register float32x2_t d asm("d1") = vsub_f32(vget_low_f32(k), vrev64_f32(vget_low_f32(k)));
			__asm__("vdiv.f32 s0, s0, s2" : "+w"(q) : "w"(d));
			vst1q_f32(kb + K_INV, vdupq_lane_f32(q, 0));
		}
		x4_const c;
		c.one = vdupq_n_f32(1.0f);
		c.mone = vdupq_n_f32(-1.0f);
		c.one16 = vdupq_n_u16(1);

		uint8_t *o = out + REC;
		if (!flag_b) {
			for (int g = n >> 2; g > 0; g--) {
				__builtin_prefetch(s + 8 * SRC);   /* two groups ahead, every line */
				__builtin_prefetch(s + 8 * SRC + 32);
				__builtin_prefetch(s + 8 * SRC + 64);
				__builtin_prefetch(s + 8 * SRC + 96);
				__builtin_prefetch(s + 8 * SRC + 128);
				x4_group(&s, &o, kb, c, 0);
			}
		} else {
			for (int g = n >> 2; g > 0; g--) {
				__builtin_prefetch(s + 8 * SRC);
				__builtin_prefetch(s + 8 * SRC + 32);
				__builtin_prefetch(s + 8 * SRC + 64);
				__builtin_prefetch(s + 8 * SRC + 96);
				__builtin_prefetch(s + 8 * SRC + 128);
				x4_group(&s, &o, kb, c, 1);
			}
		}
		int rem = n & 3;
		if (rem) {
			uint32_t sb[4 * SRC / 4], ob[4 * REC / 4];
			memcpy(sb, s, (size_t)rem * SRC);
			for (int j = rem; j < 4; j++)
				memcpy(sb + j * (SRC / 4), sb + (rem - 1) * (SRC / 4), SRC);
			const uint8_t *ts = (const uint8_t *)sb;
			uint8_t *to = (uint8_t *)ob;
			if (!flag_b)
				x4_group(&ts, &to, kb, c, 0);
			else
				x4_group(&ts, &to, kb, c, 1);
			memcpy(o, ob, (size_t)rem * REC);
		}
	}
	uint32_t *hdr = (uint32_t *)out;
	for (int k = 0; k < 9; k++)
		hdr[k] = desc[k];
	hdr[3] = 0x08003032;
	hdr[4] = (uint32_t)(uintptr_t)out + REC;
	return 1;
}

/* ---- non-fog kernels: FUN_000107a0 (32B out), FUN_00006724 (28B out), FUN_00010538 (tri lists) ---- */

static inline uint32_t x4_lit_col(uint32_t mat, const float *lit)
{
	const uint32_t mb[4] = { (mat >> 16) & 0xffu, (mat >> 8) & 0xffu, mat & 0xffu, mat >> 24 };
	const uint32x4_t mc = vcvtq_u32_f32(vmulq_f32(vcvtq_f32_u32(vld1q_u32(mb)), vld1q_f32(lit + 1)));
	return vgetq_lane_u32(mc, 2) | (vgetq_lane_u32(mc, 1) << 8) |
	       (vgetq_lane_u32(mc, 0) << 16) | (vgetq_lane_u32(mc, 3) << 24);
}

/* Build M = ((world * view) * proj) * viewport and texture matrix columns into kb. */
static inline void x4_setup_mvp(const uint32_t *p, float *kb)
{
	const float *world = (const float *)(uintptr_t)p[1];
	const float32x4x4_t wc = vld4q_f32(world);
	float32x4_t wv[4], mvp[4], m[4];
	x4_cols(wv, wc.val, (const float *)(uintptr_t)p[2]);
	x4_cols(mvp, wv, (const float *)(uintptr_t)p[3]);
	x4_cols(m, mvp, (const float *)(uintptr_t)p[4]);
	vst1q_f32(kb + K_MX, m[0]);
	vst1q_f32(kb + K_MY, m[1]);
	vst1q_f32(kb + K_MZ, m[2]);
	vst1q_f32(kb + K_MW, m[3]);
	const float *tm = world + 16;
	const float32x2_t k89 = vmul_n_f32(vld1_f32(tm + 8), 0.0f);
	const float32x2x2_t t0 = vtrn_f32(vld1_f32(tm), vld1_f32(tm + 4));
	const float32x2x2_t t1 = vtrn_f32(k89, vld1_f32(tm + 12));
	vst1q_f32(kb + K_TU, vcombine_f32(t0.val[0], t1.val[0]));
	vst1q_f32(kb + K_TV, vcombine_f32(t0.val[1], t1.val[1]));
}

/* 4 vertices for FUN_000107a0 / FUN_00010538: 36B in -> 32B out (x,y,z,w, col, u,v, fog),
 * with FUN_00016654's perspective divide (and z >= 1 && W < 1000 clamp) on M = W*V*P*VP. */
static inline __attribute__((always_inline)) void x4_group_32(const uint8_t **ps, uint8_t **po, const float *kp,
                                                              const float32x4_t one)
{
	const uint8_t *s = *ps;
	uint8_t *o = *po;
	__asm__ volatile("" : "+r"(kp));
	kp = (const float *)__builtin_assume_aligned(kp, 16);

	float32x4_t qx, qy, qz, qu, qv;
	{
		register float32x4_t lx asm("q8"), ly asm("q9"), lz asm("q10");
		register float32x4_t lu asm("q12"), lv asm("q13");
		__asm__ volatile(
			"vld3.32 {d16[0], d18[0], d20[0]}, [%[s]], %[k28]\n\t"
			"vld2.32 {d24[0], d26[0]}, [%[s]]!\n\t"
			"vld3.32 {d16[1], d18[1], d20[1]}, [%[s]], %[k28]\n\t"
			"vld2.32 {d24[1], d26[1]}, [%[s]]!\n\t"
			"vld3.32 {d17[0], d19[0], d21[0]}, [%[s]], %[k28]\n\t"
			"vld2.32 {d25[0], d27[0]}, [%[s]]!\n\t"
			"vld3.32 {d17[1], d19[1], d21[1]}, [%[s]], %[k28]\n\t"
			"vld2.32 {d25[1], d27[1]}, [%[s]]!"
			: "=w"(lx), "=w"(ly), "=w"(lz), "=w"(lu), "=w"(lv), [s] "+r"(s)
			: [k28] "r"(28)
			: "memory");
		qx = lx;
		qy = ly;
		qz = lz;
		qu = lu;
		qv = lv;
	}

	const float32x4_t W = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MW));
	const float32x4_t X = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MX));
	register float32x4_t rq asm("q6") = one;
	register float32x4_t wq asm("q7") = W;
	X4_DIV0(rq, wq);

	const float32x4_t Y = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MY));
	const float32x4_t Z = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MZ));
	X4_DIV1(rq, wq);

	const float32x4_t U = X4_ROW(qu, qv, one, one, vld1q_f32(kp + K_TU));
	const float32x4_t V = X4_ROW(qu, qv, one, one, vld1q_f32(kp + K_TV));
	X4_DIV2(rq, wq);

	const uint32x4_t w0 = vceqq_f32(W, vdupq_n_f32(0.0f));
	const float32x4_t w = x4_bic(W, w0);
	const float32x4_t kfn = vld1q_f32(kp + K_FN);
	const float32x4_t far = vdupq_lane_f32(vget_low_f32(kfn), 0), near = vdupq_lane_f32(vget_low_f32(kfn), 1);
	float32x4_t fog = vmulq_f32(vsubq_f32(far, w), vld1q_f32(kp + K_INV));
	fog = vbslq_f32(vcgtq_f32(near, w), one, fog);
	fog = x4_bic(fog, vcgtq_f32(w, far));
	X4_DIV3(rq, wq);

	const float32x4_t k1000 = vdupq_lane_f32(vget_high_f32(kfn), 0);
	const float32x4_t f = vmulq_lane_f32(vsubq_f32(k1000, W), vget_high_f32(kfn), 1);
	const uint32x4_t wnear = vcltq_f32(W, k1000);
	const float32x4_t col = vld1q_f32(kp + K_MAT);
	{
		register float32x4_t r0 asm("q8") = col, r1 asm("q9") = U, r2 asm("q10") = V, r3 asm("q11") = fog;
		uint8_t *q = o + 16;
		__asm__ volatile(
			"vst4.32 {d16[0], d18[0], d20[0], d22[0]}, [%[q]], %[k32]\n\t"
			"vst4.32 {d16[1], d18[1], d20[1], d22[1]}, [%[q]], %[k32]\n\t"
			"vst4.32 {d17[0], d19[0], d21[0], d23[0]}, [%[q]], %[k32]\n\t"
			"vst4.32 {d17[1], d19[1], d21[1], d23[1]}, [%[q]]"
			: [q] "+r"(q)
			: "w"(r0), "w"(r1), "w"(r2), "w"(r3), [k32] "r"(32)
			: "memory");
	}

	const float32x4_t R = rq;
	const float32x4_t xf = vmulq_f32(X, f), yf = vmulq_f32(Y, f);
	float32x4_t z = vmulq_f32(Z, R);
	float32x4_t x = vmulq_f32(X, R);
	float32x4_t y = vmulq_f32(Y, R);
	const uint32x4_t usef = vandq_u32(vcgeq_f32(z, one), wnear);
	x = x4_bic(vbslq_f32(usef, xf, x), w0);
	y = x4_bic(vbslq_f32(usef, yf, y), w0);
	z = x4_bic(z, w0);
	{
		register float32x4_t r0 asm("q8") = x, r1 asm("q9") = y, r2 asm("q10") = z, r3 asm("q11") = w;
		uint8_t *q = o;
		__asm__ volatile(
			"vst4.32 {d16[0], d18[0], d20[0], d22[0]}, [%[q]], %[k32]\n\t"
			"vst4.32 {d16[1], d18[1], d20[1], d22[1]}, [%[q]], %[k32]\n\t"
			"vst4.32 {d17[0], d19[0], d21[0], d23[0]}, [%[q]], %[k32]\n\t"
			"vst4.32 {d17[1], d19[1], d21[1], d23[1]}, [%[q]], %[k32]"
			: [q] "+r"(q)
			: "w"(r0), "w"(r1), "w"(r2), "w"(r3), [k32] "r"(32)
			: "memory");
	}
	*ps = s;
	*po = o + 128;
}

int stage_xform4_107a0(const uint32_t *p)
{
	const uint32_t *desc = (const uint32_t *)(uintptr_t)p[0];
	if (desc[3] != 0x35)
		return 1;
	uint8_t *out = (uint8_t *)(uintptr_t)p[7];
	int n = (int)desc[5];
	if (n >= 1) {
		if (x4_denormal(p[11]) || x4_denormal(p[12]))
			return 0;
		const uint8_t *s = (const uint8_t *)(uintptr_t)desc[4];
		__builtin_prefetch(s);
		__builtin_prefetch(s + 32);
		__builtin_prefetch(s + 64);
		__builtin_prefetch(s + 96);
		__builtin_prefetch(s + 128);
		float kb[K_N] __attribute__((aligned(16)));
		x4_setup_mvp(p, kb);
		uint32_t col = x4_lit_col(p[10], (const float *)(uintptr_t)p[5]);
		vst1q_u32((uint32_t *)(kb + K_MAT), vdupq_n_u32(col));
		{
			const uint32_t fn[4] = { p[12], p[11], 0x447a0000, 0x3a83126f };
			const float32x4_t k = vreinterpretq_f32_u32(vld1q_u32(fn));
			vst1q_f32(kb + K_FN, k);
			register float32x2_t q asm("d0") = vdup_n_f32(1.0f);
			register float32x2_t d asm("d1") = vsub_f32(vget_low_f32(k), vrev64_f32(vget_low_f32(k)));
			__asm__("vdiv.f32 s0, s0, s2" : "+w"(q) : "w"(d));
			vst1q_f32(kb + K_INV, vdupq_lane_f32(q, 0));
		}
		const float32x4_t one = vdupq_n_f32(1.0f);
		uint8_t *o = out + REC;
		for (int g = n >> 2; g > 0; g--) {
			__builtin_prefetch(s + 8 * SRC);
			__builtin_prefetch(s + 8 * SRC + 64);
			__builtin_prefetch(s + 8 * SRC + 128);
			x4_group_32(&s, &o, kb, one);
		}
		int rem = n & 3;
		if (rem) {
			uint32_t sb[4 * SRC / 4], ob[4 * 8];
			memcpy(sb, s, (size_t)rem * SRC);
			for (int j = rem; j < 4; j++)
				memcpy(sb + j * (SRC / 4), sb + (rem - 1) * (SRC / 4), SRC);
			const uint8_t *ts = (const uint8_t *)sb;
			uint8_t *to = (uint8_t *)ob;
			x4_group_32(&ts, &to, kb, one);
			memcpy(o, ob, (size_t)rem * 32u);
		}
	}
	uint32_t *hdr = (uint32_t *)out;
	for (int k = 0; k < 9; k++)
		hdr[k] = desc[k];
	hdr[3] = 0x08000032;
	hdr[4] = (uint32_t)(uintptr_t)out + REC;
	return 1;
}

/* 4 vertices for FUN_00006724: 36B in -> 28B out (x,y,z,w, colmod, u,v),
 * with FUN_00016654's perspective divide (and z >= 1 && W < 1000 clamp) on M = W*V*P*VP. */
static inline __attribute__((always_inline)) void x4_group_28(const uint8_t **ps, uint8_t **po, const float *kp,
                                                              const float32x4_t one, const uint16x8_t one16)
{
	const uint8_t *s = *ps;
	uint8_t *o = *po;
	__asm__ volatile("" : "+r"(kp));
	kp = (const float *)__builtin_assume_aligned(kp, 16);

	float32x4_t qx, qy, qz, qu, qv;
	uint8x16_t c8;
	{
		register float32x4_t lx asm("q8"), ly asm("q9"), lz asm("q10");
		register float32x4_t lc asm("q11"), lu asm("q12"), lv asm("q13");
		__asm__ volatile(
			"vld3.32 {d16[0], d18[0], d20[0]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d22[0], d24[0], d26[0]}, [%[s]]!\n\t"
			"vld3.32 {d16[1], d18[1], d20[1]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d22[1], d24[1], d26[1]}, [%[s]]!\n\t"
			"vld3.32 {d17[0], d19[0], d21[0]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d23[0], d25[0], d27[0]}, [%[s]]!\n\t"
			"vld3.32 {d17[1], d19[1], d21[1]}, [%[s]], %[k24]\n\t"
			"vld3.32 {d23[1], d25[1], d27[1]}, [%[s]]!"
			: "=w"(lx), "=w"(ly), "=w"(lz), "=w"(lc), "=w"(lu), "=w"(lv), [s] "+r"(s)
			: [k24] "r"(24)
			: "memory");
		qx = lx;
		qy = ly;
		qz = lz;
		c8 = vreinterpretq_u8_f32(lc);
		qu = lu;
		qv = lv;
	}

	const float32x4_t W = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MW));
	const float32x4_t X = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MX));
	register float32x4_t rq asm("q6") = one;
	register float32x4_t wq asm("q7") = W;
	X4_DIV0(rq, wq);

	const float32x4_t Y = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MY));
	const float32x4_t Z = X4_ROW(qx, qy, qz, one, vld1q_f32(kp + K_MZ));
	X4_DIV1(rq, wq);

	const float32x4_t U = X4_ROW(qu, qv, one, one, vld1q_f32(kp + K_TU));
	const float32x4_t V = X4_ROW(qu, qv, one, one, vld1q_f32(kp + K_TV));
	X4_DIV2(rq, wq);

	const uint8x16_t mat = vreinterpretq_u8_f32(vld1q_f32(kp + K_MAT));
	uint16x8_t pl = vmull_u8(vget_low_u8(c8), vget_low_u8(mat));
	uint16x8_t ph = vmull_u8(vget_high_u8(c8), vget_high_u8(mat));
	pl = vsraq_n_u16(pl, pl, 8);
	ph = vsraq_n_u16(ph, ph, 8);
	const float32x4_t rgba = vreinterpretq_f32_u8(vcombine_u8(vshrn_n_u16(vaddq_u16(pl, one16), 8),
	                                                          vshrn_n_u16(vaddq_u16(ph, one16), 8)));
	const uint32x4_t w0 = vceqq_f32(W, vdupq_n_f32(0.0f));
	const float32x4_t w = x4_bic(W, w0);
	X4_DIV3(rq, wq);

	const float32x4_t kfn = vld1q_f32(kp + K_FN);
	const float32x4_t k1000 = vdupq_lane_f32(vget_high_f32(kfn), 0);
	const float32x4_t f = vmulq_lane_f32(vsubq_f32(k1000, W), vget_high_f32(kfn), 1);
	const uint32x4_t wnear = vcltq_f32(W, k1000);
	{
		register float32x4_t r0 asm("q8") = rgba, r1 asm("q9") = U, r2 asm("q10") = V;
		uint8_t *q = o + 16;
		__asm__ volatile(
			"vst3.32 {d16[0], d18[0], d20[0]}, [%[q]], %[k28]\n\t"
			"vst3.32 {d16[1], d18[1], d20[1]}, [%[q]], %[k28]\n\t"
			"vst3.32 {d17[0], d19[0], d21[0]}, [%[q]], %[k28]\n\t"
			"vst3.32 {d17[1], d19[1], d21[1]}, [%[q]]"
			: [q] "+r"(q)
			: "w"(r0), "w"(r1), "w"(r2), [k28] "r"(28)
			: "memory");
	}

	const float32x4_t R = rq;
	const float32x4_t xf = vmulq_f32(X, f), yf = vmulq_f32(Y, f);
	float32x4_t z = vmulq_f32(Z, R);
	float32x4_t x = vmulq_f32(X, R);
	float32x4_t y = vmulq_f32(Y, R);
	const uint32x4_t usef = vandq_u32(vcgeq_f32(z, one), wnear);
	x = x4_bic(vbslq_f32(usef, xf, x), w0);
	y = x4_bic(vbslq_f32(usef, yf, y), w0);
	z = x4_bic(z, w0);
	{
		register float32x4_t r0 asm("q8") = x, r1 asm("q9") = y, r2 asm("q10") = z, r3 asm("q11") = w;
		uint8_t *q = o;
		__asm__ volatile(
			"vst4.32 {d16[0], d18[0], d20[0], d22[0]}, [%[q]], %[k28]\n\t"
			"vst4.32 {d16[1], d18[1], d20[1], d22[1]}, [%[q]], %[k28]\n\t"
			"vst4.32 {d17[0], d19[0], d21[0], d23[0]}, [%[q]], %[k28]\n\t"
			"vst4.32 {d17[1], d19[1], d21[1], d23[1]}, [%[q]], %[k28]"
			: [q] "+r"(q)
			: "w"(r0), "w"(r1), "w"(r2), "w"(r3), [k28] "r"(28)
			: "memory");
	}
	*ps = s;
	*po = o + 112;
}

int stage_xform4_6724(const uint32_t *p)
{
	const uint32_t *desc = (const uint32_t *)(uintptr_t)p[0];
	if (desc[3] != 0x35)
		return 1;
	uint8_t *out = (uint8_t *)(uintptr_t)p[7];
	int n = (int)desc[5];
	if (n >= 1) {
		const uint8_t *s = (const uint8_t *)(uintptr_t)desc[4];
		__builtin_prefetch(s);
		__builtin_prefetch(s + 32);
		__builtin_prefetch(s + 64);
		__builtin_prefetch(s + 96);
		__builtin_prefetch(s + 128);
		float kb[K_N] __attribute__((aligned(16)));
		x4_setup_mvp(p, kb);
		vst1q_u32((uint32_t *)(kb + K_MAT), vld1q_dup_u32(&p[10]));
		const uint32_t fn[4] = { 0, 0, 0x447a0000, 0x3a83126f };
		vst1q_u32((uint32_t *)(kb + K_FN), vld1q_u32(fn));
		const float32x4_t one = vdupq_n_f32(1.0f);
		const uint16x8_t one16 = vdupq_n_u16(1);
		uint8_t *o = out + REC;
		for (int g = n >> 2; g > 0; g--) {
			__builtin_prefetch(s + 8 * SRC);
			__builtin_prefetch(s + 8 * SRC + 64);
			__builtin_prefetch(s + 8 * SRC + 128);
			x4_group_28(&s, &o, kb, one, one16);
		}
		int rem = n & 3;
		if (rem) {
			uint32_t sb[4 * SRC / 4], ob[4 * 7];
			memcpy(sb, s, (size_t)rem * SRC);
			for (int j = rem; j < 4; j++)
				memcpy(sb + j * (SRC / 4), sb + (rem - 1) * (SRC / 4), SRC);
			const uint8_t *ts = (const uint8_t *)sb;
			uint8_t *to = (uint8_t *)ob;
			x4_group_28(&ts, &to, kb, one, one16);
			memcpy(o, ob, (size_t)rem * 28u);
		}
	}
	uint32_t *hdr = (uint32_t *)out;
	for (int k = 0; k < 9; k++)
		hdr[k] = desc[k];
	hdr[3] = 0x32;
	hdr[4] = (uint32_t)(uintptr_t)out + REC;
	return 1;
}

/* FUN_00010538: transforms unique vertices once with 4-wide NEON, then expands
 * each strip into lone triangles (K_TRIS / 0x08000032) with per-group lit color. */
int stage_xform4_10538(const uint32_t *p)
{
	static uint32_t tmp_v[4096 * 8] __attribute__((aligned(16)));
	const uint32_t *desc = (const uint32_t *)(uintptr_t)p[0];
	if (desc[3] != 0x35)
		return 1;
	int n = (int)desc[5];
	int ns = (int)desc[1];
	if (n > 4096 || x4_denormal(p[11]) || x4_denormal(p[12]))
		return 0;
	uint8_t *out = (uint8_t *)(uintptr_t)p[7];
	uint32_t off = REC + 6u * (uint32_t)ns;
	off += ((uint32_t)(uintptr_t)out + off) & 3u;
	uint32_t *vout_start = (uint32_t *)(out + off);
	if (ns >= 1) {
		if (n >= 1) {
			const uint8_t *s = (const uint8_t *)(uintptr_t)desc[4];
			float kb[K_N] __attribute__((aligned(16)));
			x4_setup_mvp(p, kb);
			vst1q_u32((uint32_t *)(kb + K_MAT), vdupq_n_u32(0));
			{
				const uint32_t fn[4] = { p[12], p[11], 0x447a0000, 0x3a83126f };
				const float32x4_t k = vreinterpretq_f32_u32(vld1q_u32(fn));
				vst1q_f32(kb + K_FN, k);
				register float32x2_t q asm("d0") = vdup_n_f32(1.0f);
				register float32x2_t d asm("d1") = vsub_f32(vget_low_f32(k), vrev64_f32(vget_low_f32(k)));
				__asm__("vdiv.f32 s0, s0, s2" : "+w"(q) : "w"(d));
				vst1q_f32(kb + K_INV, vdupq_lane_f32(q, 0));
			}
			const float32x4_t one = vdupq_n_f32(1.0f);
			uint8_t *o = (uint8_t *)tmp_v;
			for (int g = n >> 2; g > 0; g--)
				x4_group_32(&s, &o, kb, one);
			int rem = n & 3;
			if (rem) {
				uint32_t sb[4 * SRC / 4], ob[4 * 8];
				memcpy(sb, s, (size_t)rem * SRC);
				for (int j = rem; j < 4; j++)
					memcpy(sb + j * (SRC / 4), sb + (rem - 1) * (SRC / 4), SRC);
				const uint8_t *ts = (const uint8_t *)sb;
				uint8_t *to = (uint8_t *)ob;
				x4_group_32(&ts, &to, kb, one);
				memcpy(o, ob, (size_t)rem * 32u);
			}
		}
		const uint16_t *sp = (const uint16_t *)(uintptr_t)desc[2];
		uint16_t *grp = (uint16_t *)(out + REC);
		uint32_t *vo = vout_start;
		uint32_t mat_base = p[5], mat_col = p[10];
		for (int s = 0; s < ns; s++) {
			uint32_t sn = sp[0] & 0x3fffu;
			uint16_t mat = sp[1];
			const uint16_t *idx = sp + 2;
			sp += 2 + sn;
			int32_t ntri = (int32_t)sn - 2;
			grp[2 * s] = (uint16_t)(3 * ntri);
			grp[2 * s + 1] = mat;
			if (ntri < 1)
				continue;
			uint32_t col = x4_lit_col(mat_col, (const float *)(uintptr_t)(mat_base + (uint32_t)mat * 0x4cu));
			for (int32_t t = 0; t < ntri; t++) {
				for (int k = 0; k < 3; k++, vo += 8) {
					const uint32_t *tv = tmp_v + (uint32_t)idx[t + k] * 8u;
					vst1q_u32(vo, vld1q_u32(tv));
					uint32x4_t hi = vld1q_u32(tv + 4);
					hi = vsetq_lane_u32(col, hi, 0);
					vst1q_u32(vo + 4, hi);
				}
			}
		}
	}
	uint32_t *hdr = (uint32_t *)out;
	hdr[0] = 0x404000;
	hdr[1] = (uint32_t)ns;
	hdr[2] = (uint32_t)(uintptr_t)out + REC;
	hdr[3] = 0x08000032;
	hdr[4] = (uint32_t)(uintptr_t)vout_start;
	return 1;
}
