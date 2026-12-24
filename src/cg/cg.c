/* CoreGraphics HLE (CGBitmapContext, CGImage, CGColorSpace, drawing). */
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cg.h"
#include "fs/vfs.h"
#include "log.h"
#include "sys/hle_lock.h"

static inline float fr(double v) { return (float)v; }
static inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void st32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline double clamp01(double v) { return v > 1 ? 1 : v > 0 ? v : 0; }   /* NaN -> 0 */
static inline int round_pos(double v) { return (int)floor(v + 0.5); }          /* Math.round of v >= 0 */

/* Math.max / Math.min: NaN wins, as in JS (fmax/fmin would drop it) */
static inline double jmax(double a, double b) { return isnan(a) || isnan(b) ? NAN : a > b ? a : b; }
static inline double jmin(double a, double b) { return isnan(a) || isnan(b) ? NAN : a < b ? a : b; }

static int supported_blend(int mode)
{
	return mode == 0 || mode == 1 || mode == 2 || mode == 4 || mode == 5 || mode == 10 || mode == 11 ||
	       (mode >= 16 && mode <= 27);
}

static void warn_blend(int mode)
{
	char key[32];
	snprintf(key, sizeof(key), "cg:blend:%d", mode);
	objc_warn_once(key, "cg: blend mode %d drawn as normal", mode);
}

/* ---- CGAffineTransform [a, b, c, d, tx, ty]: x' = a x + c y + tx, y' = b x + d y + ty ---- */

const CGAffineTransform CG_IDENTITY = { 1, 0, 0, 1, 0, 0 };

CGAffineTransform cg_concat(CGAffineTransform t1, CGAffineTransform t2)
{
	CGAffineTransform r;
	r.a = t1.a * t2.a + t1.b * t2.c;
	r.b = t1.a * t2.b + t1.b * t2.d;
	r.c = t1.c * t2.a + t1.d * t2.c;
	r.d = t1.c * t2.b + t1.d * t2.d;
	r.tx = (t1.tx * t2.a + t1.ty * t2.c) + t2.tx;
	r.ty = (t1.tx * t2.b + t1.ty * t2.d) + t2.ty;
	return r;
}

CGAffineTransform cg_translate(CGAffineTransform t, float x, float y)
{
	CGAffineTransform m = { 1, 0, 0, 1, x, y };
	return cg_concat(m, t);
}

CGAffineTransform cg_scale(CGAffineTransform t, float sx, float sy)
{
	CGAffineTransform r = { sx * t.a, sx * t.b, sy * t.c, sy * t.d, t.tx, t.ty };
	return r;
}

CGAffineTransform cg_rotation(float angle)
{
	const float s = fr(sin(angle)), c = fr(cos(angle));
	CGAffineTransform r = { c, s, -s, c, 0, 0 };
	return r;
}

CGAffineTransform cg_rotate(CGAffineTransform t, float angle) { return cg_concat(cg_rotation(angle), t); }

int cg_invert(CGAffineTransform t, double inv[6])
{
	const double det = (double)t.a * t.d - (double)t.b * t.c;
	if (!det || !isfinite(det))
		return 0;
	const double a = t.d / det, b = -t.b / det, c = -t.c / det, d = t.a / det;
	inv[0] = a;
	inv[1] = b;
	inv[2] = c;
	inv[3] = d;
	inv[4] = -(a * t.tx + c * t.ty);
	inv[5] = -(b * t.tx + d * t.ty);
	return 1;
}

/* ---- CGRect (float semantics) ------------------------------------------------------- */

static const CGRect NULL_RECT = { { INFINITY, INFINITY }, { 0, 0 } };

static int rect_is_null(CGRect r) { return r.origin.x == INFINITY || r.origin.y == INFINITY; }

static CGRect standardize(CGRect r)
{
	if (r.size.width < 0) {
		r.origin.x = r.origin.x + r.size.width;
		r.size.width = -r.size.width;
	}
	if (r.size.height < 0) {
		r.origin.y = r.origin.y + r.size.height;
		r.size.height = -r.size.height;
	}
	return r;
}

/* Strictly disjoint rectangles give the null rectangle; touching ones an empty rectangle. */
static CGRect intersection(CGRect a, CGRect b)
{
	if (rect_is_null(a) || rect_is_null(b))
		return NULL_RECT;
	a = standardize(a);
	b = standardize(b);
	const float x0 = (float)jmax(a.origin.x, b.origin.x), y0 = (float)jmax(a.origin.y, b.origin.y);
	const float x1 = (float)jmin(a.origin.x + a.size.width, b.origin.x + b.size.width);
	const float y1 = (float)jmin(a.origin.y + a.size.height, b.origin.y + b.size.height);
	if (x1 < x0 || y1 < y0)
		return NULL_RECT;
	CGRect r = { { x0, y0 }, { x1 - x0, y1 - y0 } };
	return r;
}

CGRect hle_CGRectIntersection(CGRect a, CGRect b) { return intersection(a, b); }

/* true when the intersection has a positive area (rectangles that only touch do not intersect) */
signed char hle_CGRectIntersectsRect(CGRect a, CGRect b)
{
	CGRect r = intersection(a, b);
	return !rect_is_null(r) && r.size.width > 0 && r.size.height > 0;
}

signed char hle_CGRectContainsPoint(CGRect r, CGPoint p)
{
	if (rect_is_null(r))
		return 0;
	r = standardize(r);
	return p.x >= r.origin.x && p.x < r.origin.x + r.size.width && p.y >= r.origin.y && p.y < r.origin.y + r.size.height;
}

CGRect hle_CGRectInset(CGRect r, float dx, float dy)
{
	if (rect_is_null(r))
		return NULL_RECT;
	r = standardize(r);
	const float w = r.size.width - 2 * dx, h = r.size.height - 2 * dy;
	if (w < 0 || h < 0)
		return NULL_RECT;
	CGRect o = { { r.origin.x + dx, r.origin.y + dy }, { w, h } };
	return o;
}

CGRect hle_CGRectOffset(CGRect r, float dx, float dy)
{
	if (rect_is_null(r))
		return NULL_RECT;
	r.origin.x = r.origin.x + dx;
	r.origin.y = r.origin.y + dy;
	return r;
}

float hle_CGRectGetMinX(CGRect r) { return standardize(r).origin.x; }
float hle_CGRectGetMinY(CGRect r) { return standardize(r).origin.y; }
float hle_CGRectGetWidth(CGRect r) { return fabsf(r.size.width); }
float hle_CGRectGetHeight(CGRect r) { return fabsf(r.size.height); }
signed char hle_CGRectIsNull(CGRect r) { return rect_is_null(r); }

CGAffineTransform hle_CGAffineTransformMakeRotation(float angle) { return cg_rotation(angle); }
CGAffineTransform hle_CGAffineTransformRotate(CGAffineTransform t, float angle) { return cg_rotate(t, angle); }
CGAffineTransform hle_CGAffineTransformScale(CGAffineTransform t, float sx, float sy) { return cg_scale(t, sx, sy); }

/* NSStringFromCGRect: "{{x, y}, {w, h}}" with %g */
id hle_NSStringFromCGRect(CGRect r)
{
	char buf[128];
	snprintf(buf, sizeof(buf), "{{%g, %g}, {%g, %g}}", (double)r.origin.x, (double)r.origin.y, (double)r.size.width,
	         (double)r.size.height);
	return nsstr(buf);
}

/* ---- pixel layouts --------------------------------------------------------------------
 * CGBitmapContextCreate on iOS supports 8 bpc only in these forms (Quartz 2D
 * Programming Guide, "Supported Pixel Formats"): alpha-only 8 bpp, DeviceGray
 * 8 bpp AlphaNone, DeviceRGB 32 bpp with PremultipliedFirst/Last or
 * NoneSkipFirst/Last, in default/32Big or 32Little byte order. Everything
 * else returns NULL, as on a device. */
static int pixel_layout(int model, uint32_t bpc, uint32_t info, cg_layout *L)
{
	const uint32_t alpha = info & CG_ALPHA_MASK, order = info & CG_ORDER_MASK;
	memset(L, 0, sizeof(*L));
	if (bpc != 8 || (info & CG_FLOAT_COMPONENTS))
		return 0;
	if (alpha == CG_ALPHA_ONLY) {
		L->kind = CG_KIND_ALPHA;
		L->bpp = 1;
		L->premul = 1;
		return 1;
	}
	if (model == CG_MODEL_GRAY) {
		if (alpha != CG_ALPHA_NONE)
			return 0;
		L->kind = CG_KIND_GRAY;
		L->bpp = 1;
		L->a = -1;
		L->skip = 1;
		return 1;
	}
	if (model != CG_MODEL_RGB)
		return 0;
	if (alpha == CG_ALPHA_NONE || alpha == CG_ALPHA_LAST || alpha == CG_ALPHA_FIRST)
		return 0;
	if (order == CG_ORDER_16LITTLE || order == CG_ORDER_16BIG)
		return 0;
	const int first = alpha == CG_ALPHA_PREMULTIPLIED_FIRST || alpha == CG_ALPHA_NONE_SKIP_FIRST;
	int r, g, b, a;
	if (first) {
		a = 0; r = 1; g = 2; b = 3;
	} else {
		r = 0; g = 1; b = 2; a = 3;
	}
	if (order == CG_ORDER_32LITTLE) {
		r = 3 - r; g = 3 - g; b = 3 - b; a = 3 - a;
	}
	L->kind = CG_KIND_RGB;
	L->bpp = 4;
	L->r = r; L->g = g; L->b = b; L->a = a;
	L->skip = alpha == CG_ALPHA_NONE_SKIP_FIRST || alpha == CG_ALPHA_NONE_SKIP_LAST;
	L->premul = !L->skip;
	L->rgba = r == 0 && g == 1 && b == 2 && a == 3;
	return 1;
}

/* canonical premultiplied RGBA (little-endian u32: A B G R from the top) -> layout u32 */
static inline uint32_t pack_px(const cg_layout *L, uint32_t p)
{
	if (L->rgba)
		return L->skip ? p | 0xff000000u : p;
	return ((p & 255) << (L->r * 8)) | (((p >> 8) & 255) << (L->g * 8)) | (((p >> 16) & 255) << (L->b * 8)) |
	       ((L->skip ? 255u : p >> 24) << (L->a * 8));
}
static inline int pack_identity(const cg_layout *L) { return L->rgba && !L->skip; }

/* straight RGBA u32 -> premultiplied, round(c * a / 255) exactly */
static inline uint32_t premul_px(uint32_t p)
{
	const uint32_t a = p >> 24;
	if (a == 255)
		return p;
	if (a == 0)
		return 0;
	uint32_t t = (p & 255) * a + 128;
	const uint32_t r = (t + (t >> 8)) >> 8;
	t = ((p >> 8) & 255) * a + 128;
	const uint32_t g = (t + (t >> 8)) >> 8;
	t = ((p >> 16) & 255) * a + 128;
	return r | (g << 8) | (((t + (t >> 8)) >> 8) << 16) | (a << 24);
}

/* straight RGBA -> premultiplied RGBA, new buffer */
static uint8_t *premultiply(const uint8_t *src, uint32_t npx)
{
	uint8_t *out = malloc((size_t)npx * 4);
	if (!out)
		return NULL;
	for (uint32_t i = 0; i < npx; i++)
		st32(out + i * 4, premul_px(ld32(src + i * 4)));
	return out;
}

static inline double luma(double r, double g, double b) { return r == g && g == b ? r : 0.299 * r + 0.587 * g + 0.114 * b; }

/* ---- one pixel, generic compositing (premultiplied, 0..1): R = cov * B(S, D) + (1 - cov) * D ---- */
static void composite(uint8_t *p, const cg_layout *L, double Sr, double Sg, double Sb, double Sa, double cov, int mode)
{
	double Dr, Dg, Db, Da;
	if (L->kind == CG_KIND_RGB) {
		Dr = p[L->r] / 255.0;
		Dg = p[L->g] / 255.0;
		Db = p[L->b] / 255.0;
		Da = L->skip ? 1 : p[L->a] / 255.0;
	} else if (L->kind == CG_KIND_GRAY) {
		Dr = Dg = Db = p[0] / 255.0;
		Da = 1;
	} else {
		Dr = Dg = Db = 0;
		Da = p[0] / 255.0;
	}
	double Rr, Rg, Rb, Ra;
	switch (mode) {
	case 17:   /* copy */
		Rr = Sr; Rg = Sg; Rb = Sb; Ra = Sa;
		break;
	case 16:   /* clear */
		Rr = Rg = Rb = Ra = 0;
		break;
	case 18:   /* source in */
		Rr = Sr * Da; Rg = Sg * Da; Rb = Sb * Da; Ra = Sa * Da;
		break;
	case 19: { /* source out */
		const double k = 1 - Da;
		Rr = Sr * k; Rg = Sg * k; Rb = Sb * k; Ra = Sa * k;
		break;
	}
	case 20: { /* source atop */
		const double k = 1 - Sa;
		Rr = Sr * Da + Dr * k; Rg = Sg * Da + Dg * k; Rb = Sb * Da + Db * k; Ra = Da;
		break;
	}
	case 21: { /* destination over */
		const double k = 1 - Da;
		Rr = Sr * k + Dr; Rg = Sg * k + Dg; Rb = Sb * k + Db; Ra = Sa * k + Da;
		break;
	}
	case 22:   /* destination in */
		Rr = Dr * Sa; Rg = Dg * Sa; Rb = Db * Sa; Ra = Da * Sa;
		break;
	case 23: { /* destination out */
		const double k = 1 - Sa;
		Rr = Dr * k; Rg = Dg * k; Rb = Db * k; Ra = Da * k;
		break;
	}
	case 24: { /* destination atop */
		const double k = 1 - Da;
		Rr = Sr * k + Dr * Sa; Rg = Sg * k + Dg * Sa; Rb = Sb * k + Db * Sa; Ra = Sa;
		break;
	}
	case 25: { /* xor */
		const double ks = 1 - Da, kd = 1 - Sa;
		Rr = Sr * ks + Dr * kd; Rg = Sg * ks + Dg * kd; Rb = Sb * ks + Db * kd; Ra = Sa * ks + Da * kd;
		break;
	}
	case 26:   /* plus darker */
		Rr = fmax(0, 1 - ((1 - Dr) + (1 - Sr))); Rg = fmax(0, 1 - ((1 - Dg) + (1 - Sg)));
		Rb = fmax(0, 1 - ((1 - Db) + (1 - Sb))); Ra = fmax(0, 1 - ((1 - Da) + (1 - Sa)));
		break;
	case 27:   /* plus lighter */
		Rr = fmin(1, Sr + Dr); Rg = fmin(1, Sg + Dg); Rb = fmin(1, Sb + Db); Ra = fmin(1, Sa + Da);
		break;
	case 1: {  /* multiply */
		const double ks = 1 - Da, kd = 1 - Sa;
		Rr = Sr * ks + Dr * kd + Sr * Dr; Rg = Sg * ks + Dg * kd + Sg * Dg; Rb = Sb * ks + Db * kd + Sb * Db;
		Ra = Sa + Da - Sa * Da;
		break;
	}
	case 2:    /* screen */
		Rr = Sr + Dr - Sr * Dr; Rg = Sg + Dg - Sg * Dg; Rb = Sb + Db - Sb * Db; Ra = Sa + Da - Sa * Da;
		break;
	case 4:    /* darken */
		Rr = Sr + Dr - fmax(Sr * Da, Dr * Sa); Rg = Sg + Dg - fmax(Sg * Da, Dg * Sa);
		Rb = Sb + Db - fmax(Sb * Da, Db * Sa); Ra = Sa + Da - Sa * Da;
		break;
	case 5:    /* lighten */
		Rr = Sr + Dr - fmin(Sr * Da, Dr * Sa); Rg = Sg + Dg - fmin(Sg * Da, Dg * Sa);
		Rb = Sb + Db - fmin(Sb * Da, Db * Sa); Ra = Sa + Da - Sa * Da;
		break;
	case 10:   /* difference */
		Rr = Sr + Dr - 2 * fmin(Sr * Da, Dr * Sa); Rg = Sg + Dg - 2 * fmin(Sg * Da, Dg * Sa);
		Rb = Sb + Db - 2 * fmin(Sb * Da, Db * Sa); Ra = Sa + Da - Sa * Da;
		break;
	case 11:   /* exclusion */
		Rr = Sr + Dr - 2 * Sr * Dr; Rg = Sg + Dg - 2 * Sg * Dg; Rb = Sb + Db - 2 * Sb * Db; Ra = Sa + Da - Sa * Da;
		break;
	default: { /* normal */
		const double k = 1 - Sa;
		Rr = Sr + Dr * k; Rg = Sg + Dg * k; Rb = Sb + Db * k; Ra = Sa + Da * k;
	}
	}
	if (cov < 1) {
		Rr = Dr + (Rr - Dr) * cov;
		Rg = Dg + (Rg - Dg) * cov;
		Rb = Db + (Rb - Db) * cov;
		Ra = Da + (Ra - Da) * cov;
	}
	if (L->kind == CG_KIND_RGB) {
		p[L->r] = (uint8_t)round_pos(clamp01(Rr) * 255);
		p[L->g] = (uint8_t)round_pos(clamp01(Rg) * 255);
		p[L->b] = (uint8_t)round_pos(clamp01(Rb) * 255);
		p[L->a] = L->skip ? 255 : (uint8_t)round_pos(clamp01(Ra) * 255);
	} else if (L->kind == CG_KIND_GRAY) {
		p[0] = (uint8_t)round_pos(clamp01(luma(Rr, Rg, Rb)) * 255);
	} else {
		p[0] = (uint8_t)round_pos(clamp01(Ra) * 255);
	}
}

/* ---- objects ---------------------------------------------------------------------------- */

typedef struct { int model, n; } space_state;
static const space_state SPACE_RGB = { CG_MODEL_RGB, 3 }, SPACE_GRAY = { CG_MODEL_GRAY, 1 };

static int is_obj_of(id obj, Class c) { return obj && !(obj & 3) && c && object_class(obj) == c; }

cg_ctx *cg_context(id obj) { return is_obj_of(obj, CLS("CGContext")) ? objc_state(obj) : NULL; }
cg_image *cg_image_of(id obj) { return is_obj_of(obj, CLS("CGImage")) ? objc_state(obj) : NULL; }

int cg_space_model(id obj)
{
	const space_state *s = is_obj_of(obj, CLS("CGColorSpace")) ? objc_state(obj) : NULL;
	return s ? s->model : -1;
}

id cg_color_space_create(int model)
{
	id o = objc_alloc(CLS("CGColorSpace"));
	objc_set_state(o, (void *)(model == CG_MODEL_GRAY ? &SPACE_GRAY : &SPACE_RGB), NULL);
	return o;
}

static void image_free(void *p)
{
	cg_image *s = p;
	if (s->pm != s->rgba)
		free(s->pm);
	free(s->rgba);
	free(s);
}

id cg_image_create(int w, int h, uint8_t *rgba, uint8_t *pm, int has_alpha, int gray, int alpha_info)
{
	cg_image *s = calloc(1, sizeof(*s));
	if (!s)
		return 0;
	s->w = w;
	s->h = h;
	s->rgba = rgba;
	s->pm = pm ? pm : has_alpha ? NULL : rgba;
	s->has_alpha = has_alpha;
	s->gray = gray;
	s->alpha_info = alpha_info >= 0 ? (uint32_t)alpha_info
	                : has_alpha ? (rgba ? CG_ALPHA_LAST : CG_ALPHA_PREMULTIPLIED_LAST) : CG_ALPHA_NONE_SKIP_LAST;
	id o = objc_alloc(CLS("CGImage"));
	objc_set_state(o, s, image_free);
	return o;
}

/* decoded image -> CGImage (+1); CgBI images keep their stored premultiplied
 * bytes (the straight copy is made when something asks for it) */
id cg_image_create_decoded(img_image *img)
{
	uint8_t *data = img->data;
	img->data = NULL;
	if (img->premultiplied)
		return cg_image_create(img->width, img->height, NULL, data, 1, 0, CG_ALPHA_PREMULTIPLIED_LAST);
	return cg_image_create(img->width, img->height, data, NULL, img->has_alpha, 0,
	                       img->has_alpha ? CG_ALPHA_LAST : CG_ALPHA_NONE_SKIP_LAST);
}

const uint8_t *cg_image_straight(cg_image *img)
{
	if (!img->rgba && img->pm) {
		img->rgba = malloc((size_t)img->w * img->h * 4);
		if (img->rgba)
			img_unpremultiply(img->pm, img->rgba, (uint32_t)img->w * img->h);
	}
	return img->rgba;
}

const uint8_t *cg_image_premultiplied(cg_image *img)
{
	if (!img->pm && img->rgba)
		img->pm = img->has_alpha ? premultiply(img->rgba, (uint32_t)img->w * img->h) : img->rgba;
	return img->pm;
}

/* ---- graphics state --------------------------------------------------------------------- */

static cg_color initial_color(int model)
{
	cg_color c;
	memset(&c, 0, sizeof(c));
	c.a = 1;
	c.has_gray = 1;
	c.model = model;
	return c;
}

static void gstate_init(cg_gstate *g, int model)
{
	memset(g, 0, sizeof(*g));
	g->ctm = CG_IDENTITY;
	g->fill = initial_color(model);
	g->stroke = initial_color(model);
	g->line_width = 1;
	g->miter_limit = 10;
	g->alpha = 1;
	g->antialias = 1;
}

/* components (float) clamped to 0..1: RGB r g b a, gray g a */
static cg_color color_from(int model, const float *comps)
{
	cg_color c;
	memset(&c, 0, sizeof(c));
	if (model == CG_MODEL_RGB) {
		c.r = (float)clamp01(comps[0]);
		c.g = (float)clamp01(comps[1]);
		c.b = (float)clamp01(comps[2]);
		c.a = (float)clamp01(comps[3]);
		c.model = CG_MODEL_RGB;
	} else {
		c.gray = c.r = c.g = c.b = (float)clamp01(comps[0]);
		c.a = (float)clamp01(comps[1]);
		c.has_gray = 1;
		c.model = CG_MODEL_GRAY;
	}
	return c;
}

void cg_gsave(cg_ctx *st)
{
	if (st->nstack == st->cap_stack) {
		int cap = st->cap_stack ? st->cap_stack * 2 : 8;
		cg_gstate *s = realloc(st->stack, cap * sizeof(*s));
		if (!s)
			objc_fatal("cg: out of memory (graphics state stack)");
		st->stack = s;
		st->cap_stack = cap;
	}
	st->stack[st->nstack++] = st->gs;
}

void cg_grestore(cg_ctx *st)
{
	if (!st->nstack) {
		objc_warn_once("cg:restore", "cg: CGContextRestoreGState: no matching save");
		return;
	}
	st->gs = st->stack[--st->nstack];
}

/* ---- clipping and bounds (memory pixel coordinates [x0, y0, x1, y1]) ---- */

static void bounds_of(const cg_ctx *st, int b[4])
{
	if (st->gs.has_clip) {
		memcpy(b, st->gs.clip, sizeof(st->gs.clip));
	} else {
		b[0] = 0;
		b[1] = 0;
		b[2] = st->w;
		b[3] = st->h;
	}
}

static int clip_box(const cg_ctx *st, double x0, double y0, double x1, double y1, int box[4])
{
	int b[4];
	bounds_of(st, b);
	const double bx0 = jmax(b[0], floor(x0)), by0 = jmax(b[1], floor(y0));
	const double bx1 = jmin(b[2], ceil(x1)), by1 = jmin(b[3], ceil(y1));
	if (!(bx1 > bx0 && by1 > by0))
		return 0;
	box[0] = (int)bx0;
	box[1] = (int)by0;
	box[2] = (int)bx1;
	box[3] = (int)by1;
	return 1;
}

int cg_box_of(cg_ctx *st, const double *pts, int npts, int box[4])
{
	const CGAffineTransform t = st->gs.ctm;
	const double H = st->h;
	double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
	for (int i = 0; i < npts; i++) {
		const double px = pts[i * 2], py = pts[i * 2 + 1];
		const double dx = t.a * px + t.c * py + t.tx, my = H - (t.b * px + t.d * py + t.ty);
		if (dx < x0)
			x0 = dx;
		if (dx > x1)
			x1 = dx;
		if (my < y0)
			y0 = my;
		if (my > y1)
			y1 = my;
	}
	return clip_box(st, x0, y0, x1, y1, box);
}

/* ---- compositing ------------------------------------------------------------------------- */

void cg_fill_mask(cg_ctx *st, const uint8_t *mask, int x0, int y0, int mw, int mh, const cg_color *color, int mode)
{
	if (!supported_blend(mode)) {
		warn_blend(mode);
		mode = 0;
	}
	const cg_layout *L = &st->L;
	const int bpp = L->bpp;
	int b[4];
	bounds_of(st, b);
	const int cx0 = x0 > b[0] ? x0 : b[0], cy0 = y0 > b[1] ? y0 : b[1];
	const int cx1 = x0 + mw < b[2] ? x0 + mw : b[2], cy1 = y0 + mh < b[3] ? y0 + mh : b[3];
	if (cx1 <= cx0 || cy1 <= cy0)
		return;
	const double A = clamp01(color->a) * st->gs.alpha;
	/* gray, normal: the text path of MakeTextTex */
	if (L->kind == CG_KIND_GRAY && mode == 0) {
		const double g = clamp01(color->has_gray ? color->gray : luma(color->r, color->g, color->b)) * 255;
		for (int y = cy0; y < cy1; y++) {
			uint8_t *p = st->data + (size_t)y * st->bpr + cx0;
			const uint8_t *m = mask + (size_t)(y - y0) * mw + (cx0 - x0);
			for (int x = cx0; x < cx1; x++, p++, m++) {
				const int c = *m;
				if (!c)
					continue;
				const double k = c * A / 255;
				*p = (uint8_t)round_pos(g * k + *p * (1 - k));
			}
		}
		return;
	}
	const double Sr = clamp01(color->r) * A, Sg = clamp01(color->g) * A, Sb = clamp01(color->b) * A;
	const int unit = mode == 17 || mode == 16 || (mode >= 18 && mode <= 25);   /* coverage interpolates (not folded into S) */
	for (int y = cy0; y < cy1; y++) {
		uint8_t *p = st->data + (size_t)y * st->bpr + (size_t)cx0 * bpp;
		const uint8_t *m = mask + (size_t)(y - y0) * mw + (cx0 - x0);
		for (int x = cx0; x < cx1; x++, p += bpp, m++) {
			const int c = *m;
			if (!c)
				continue;
			const double cov = c / 255.0;
			if (unit)
				composite(p, L, Sr, Sg, Sb, A, cov, mode);
			else
				composite(p, L, Sr * cov, Sg * cov, Sb * cov, A * cov, 1, mode);
		}
	}
}

/* Store a row of canonical premultiplied RGBA at memory row y, columns [x0, x0 + n). */
static void store_row(cg_ctx *st, int y, int x0, int n, const uint32_t *row, int mode, double alpha)
{
	const cg_layout *L = &st->L;
	uint8_t *p = st->data + (size_t)y * st->bpr + (size_t)x0 * L->bpp;
	if (L->kind == CG_KIND_RGB && mode == 17 && alpha == 1) {
		if (pack_identity(L))
			memcpy(p, row, (size_t)n * 4);
		else
			for (int i = 0; i < n; i++)
				st32(p + i * 4, pack_px(L, row[i]));
		return;
	}
	const int plain = mode == 0 && alpha == 1;
	for (int i = 0; i < n; i++, p += L->bpp) {
		const uint32_t q = row[i], a = q >> 24;
		if (plain && a == 0)
			continue;
		if (plain && a == 255 && L->kind == CG_KIND_RGB) {
			p[L->r] = q & 255;
			p[L->g] = (q >> 8) & 255;
			p[L->b] = (q >> 16) & 255;
			p[L->a] = 255;
			continue;
		}
		composite(p, L, (q & 255) / 255.0 * alpha, ((q >> 8) & 255) / 255.0 * alpha, ((q >> 16) & 255) / 255.0 * alpha,
		          a / 255.0 * alpha, 1, mode);
	}
}

/* ---- images --------------------------------------------------------------------------------- */

static int is_int(double v) { return fabs(v - round(v)) < 1e-6; }
static inline int inside(double v, double lo, double len) { return v >= lo && v < lo + len; }
static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* rotated or skewed CTM: inverse-map every pixel centre, bilinear sampling */
static void draw_image_general(cg_ctx *st, const int box[4], double rx, double ry, double rw, double rh, cg_image *img,
                               double sx, double sy, double sw, double sh, int mode, double alpha)
{
	double inv[6];
	if (!cg_invert(st->gs.ctm, inv))
		return;
	const uint8_t *P = cg_image_premultiplied(img);
	if (!P)
		return;
	const int iw = img->w, ih = img->h, H = st->h;
	const int bx0 = box[0], by0 = box[1], by1 = box[3], n = box[2] - box[0];
	uint32_t *row = malloc((size_t)n * 4);
	uint8_t *hit = malloc(n);
	if (!row || !hit)
		goto out;
	for (int y = by0; y < by1; y++) {
		int any = 0;
		for (int i = 0; i < n; i++) {
			const double dx = bx0 + i + 0.5, dy = H - y - 0.5;
			const double ux = inv[0] * dx + inv[2] * dy + inv[4], uy = inv[1] * dx + inv[3] * dy + inv[5];
			const double u = sx + (ux - rx) / rw * sw, v = sy + (ry + rh - uy) / rh * sh;
			if (!(u >= sx && u < sx + sw && v >= sy && v < sy + sh)) {
				hit[i] = 0;
				continue;
			}
			const double fu = u - 0.5, fv = v - 0.5, fx0 = floor(fu), fy0 = floor(fv), wx = fu - fx0, wy = fv - fy0;
			const int x0 = (int)fx0, y0 = (int)fy0;
			const int ax = clampi(x0, 0, iw - 1), bx = clampi(x0 + 1, 0, iw - 1);
			const int ay = clampi(y0, 0, ih - 1), by = clampi(y0 + 1, 0, ih - 1);
			const uint32_t p00 = ld32(P + ((size_t)ay * iw + ax) * 4), p01 = ld32(P + ((size_t)ay * iw + bx) * 4);
			const uint32_t p10 = ld32(P + ((size_t)by * iw + ax) * 4), p11 = ld32(P + ((size_t)by * iw + bx) * 4);
			uint32_t q = 0;
			for (int s = 0; s < 32; s += 8) {
				const double c = ((p00 >> s) & 255) * (1 - wx) * (1 - wy) + ((p01 >> s) & 255) * wx * (1 - wy) +
				                 ((p10 >> s) & 255) * (1 - wx) * wy + ((p11 >> s) & 255) * wx * wy;
				q |= (uint32_t)round_pos(c) << s;
			}
			row[i] = q;
			hit[i] = 1;
			any = 1;
		}
		if (!any)
			continue;
		for (int i = 0; i < n;) {   /* store the covered runs */
			if (!hit[i]) {
				i++;
				continue;
			}
			int k = i;
			while (k < n && hit[k])
				k++;
			store_row(st, y, bx0 + i, k - i, row + i, mode, alpha);
			i = k;
		}
	}
out:
	free(row);
	free(hit);
}

/* the two cached horizontally resampled source rows of the bilinear stretch */
typedef struct {
	const uint8_t *P;
	int iw, cols;
	const int32_t *cx0, *cx1, *cwx;
	int key[2];
	int32_t *row[2];
	int lru;
} hrow_cache;

/* source row sr resampled horizontally (x 256 fixed point); `keep` is never evicted */
static const int32_t *hrow(hrow_cache *c, int sr, const int32_t *keep)
{
	if (c->key[0] == sr) {
		c->lru = 1;
		return c->row[0];
	}
	if (c->key[1] == sr) {
		c->lru = 0;
		return c->row[1];
	}
	const int k = c->row[c->lru] == keep ? 1 - c->lru : c->lru;
	int32_t *r = c->row[k];
	const uint8_t *base = c->P + (size_t)sr * c->iw * 4;
	for (int i = 0, o = 0; i < c->cols; i++, o += 4) {
		const uint32_t p0 = ld32(base + c->cx0[i] * 4), p1 = ld32(base + c->cx1[i] * 4);
		const int32_t w1 = c->cwx[i], w0 = 256 - w1;
		r[o] = (p0 & 255) * w0 + (p1 & 255) * w1;
		r[o + 1] = ((p0 >> 8) & 255) * w0 + ((p1 >> 8) & 255) * w1;
		r[o + 2] = ((p0 >> 16) & 255) * w0 + ((p1 >> 16) & 255) * w1;
		r[o + 3] = (p0 >> 24) * w0 + (p1 >> 24) * w1;
	}
	c->key[k] = sr;
	c->lru = 1 - k;
	return r;
}

void cg_draw_image(cg_ctx *st, const double rect[4], cg_image *img, const double *src)
{
	int mode = st->gs.blend;
	if (!supported_blend(mode)) {
		warn_blend(mode);
		mode = 0;
	}
	const double alpha = st->gs.alpha;
	if (alpha <= 0 && mode != 17 && mode != 16)
		return;
	double rx = rect[0], ry = rect[1], rw = rect[2], rh = rect[3];
	if (rw < 0) {   /* standardize */
		rx = fr(rx + rw);
		rw = -rw;
	}
	if (rh < 0) {
		ry = fr(ry + rh);
		rh = -rh;
	}
	if (!(rw > 0 && rh > 0) || !isfinite(rx + ry + rw + rh))
		return;
	const double sx = src ? src[0] : 0, sy = src ? src[1] : 0, sw = src ? src[2] : img->w, sh = src ? src[3] : img->h;
	if (!(sw > 0 && sh > 0))
		return;
	const CGAffineTransform t = st->gs.ctm;
	const double H = st->h;
	const double corners[8] = { rx, ry, rx + rw, ry, rx + rw, ry + rh, rx, ry + rh };
	int box[4];
	if (!cg_box_of(st, corners, 4, box))
		return;
	if (fabs(t.b) > 1e-9 || fabs(t.c) > 1e-9) {
		draw_image_general(st, box, rx, ry, rw, rh, img, sx, sy, sw, sh, mode, alpha);
		return;
	}
	const int bx0 = box[0], by0 = box[1], n = box[2] - box[0], nv = box[3] - box[1];
	/* axis-aligned: source coordinates per column and per row, at pixel centres */
	double *us = malloc((size_t)n * sizeof(double)), *vs = malloc((size_t)nv * sizeof(double));
	uint32_t *row = malloc((size_t)n * 4);
	int32_t *ibuf = NULL;
	if (!us || !vs || !row)
		goto out;
	for (int i = 0; i < n; i++)
		us[i] = sx + ((bx0 + i + 0.5 - t.tx) / t.a - rx) / rw * sw;
	for (int j = 0; j < nv; j++)
		vs[j] = sy + (ry + rh - (H - (by0 + j) - 0.5 - t.ty) / t.d) / rh * sh;
	const int exact = fabs(fabs(t.a * rw) - sw) < 1e-6 * sw && fabs(fabs(t.d * rh) - sh) < 1e-6 * sh &&
	                  is_int(t.a * rx + t.tx) && is_int(t.d * ry + t.ty) && is_int(sx) && is_int(sy);
	/* columns actually covered */
	int i0 = 0, i1 = n;
	while (i0 < n && !inside(us[i0], sx, sw))
		i0++;
	while (i1 > i0 && !inside(us[i1 - 1], sx, sw))
		i1--;
	if (i0 >= i1)
		goto out;
	const int cols = i1 - i0;
	if (exact) {
		ibuf = malloc((size_t)cols * sizeof(int32_t));
		if (!ibuf)
			goto out;
		int32_t *sxs = ibuf;
		for (int i = 0; i < cols; i++)
			sxs[i] = (int32_t)floor(us[i0 + i]);
		const int forward = cols < 2 || sxs[1] > sxs[0];
		/* fast path (the texture loader): rows go straight into memory, premultiplied on the way */
		const int fast = st->L.kind == CG_KIND_RGB && alpha == 1 && (mode == 17 || (mode == 0 && !img->has_alpha)) && forward;
		const int use_pm = img->pm != NULL;   /* stored premultiplied bytes (CgBI, opaque, context images) */
		const uint8_t *s32 = fast ? (use_pm ? img->pm : img->rgba) : NULL;
		const uint8_t *P = NULL;
		for (int j = 0; j < nv; j++) {
			if (!inside(vs[j], sy, sh))
				continue;
			const int srow = (int)floor(vs[j]), y = by0 + j;
			if (s32) {
				uint8_t *d = st->data + (size_t)y * st->bpr + (size_t)(bx0 + i0) * 4;
				const uint8_t *s = s32 + ((size_t)srow * img->w + sxs[0]) * 4;
				if (!use_pm) {
					for (int i = 0; i < cols; i++)
						st32(d + i * 4, pack_px(&st->L, premul_px(ld32(s + i * 4))));
				} else if (pack_identity(&st->L)) {
					memcpy(d, s, (size_t)cols * 4);
				} else {
					for (int i = 0; i < cols; i++)
						st32(d + i * 4, pack_px(&st->L, ld32(s + i * 4)));
				}
				continue;
			}
			if (!P && !(P = cg_image_premultiplied(img)))
				goto out;
			const uint8_t *base = P + (size_t)srow * img->w * 4;
			for (int i = 0; i < cols; i++)
				row[i] = ld32(base + (size_t)sxs[i] * 4);
			store_row(st, y, bx0 + i0, cols, row, mode, alpha);
		}
		goto out;
	}
	/* bilinear, separable: horizontally resampled source rows are cached */
	const uint8_t *P = cg_image_premultiplied(img);
	if (!P)
		goto out;
	const int iw = img->w, ih = img->h;
	ibuf = malloc((size_t)cols * 3 * sizeof(int32_t) + (size_t)cols * 8 * sizeof(int32_t));
	if (!ibuf)
		goto out;
	int32_t *cx0 = ibuf, *cx1 = ibuf + cols, *cwx = ibuf + 2 * cols;
	const int lastX = (int)fmin(iw, ceil(sx + sw)) - 1, firstX = (int)fmax(0, floor(sx));
	const int lastY = (int)fmin(ih, ceil(sy + sh)) - 1, firstY = (int)fmax(0, floor(sy));
	for (int i = 0; i < cols; i++) {
		const double u = us[i0 + i] - 0.5, f = floor(u);
		int a = (int)f, b = a + 1, w = round_pos((u - f) * 256);
		if (w == 256) {
			a++;
			b++;
			w = 0;
		}
		cx0[i] = a < firstX ? firstX : a > lastX ? lastX : a;
		cx1[i] = b < firstX ? firstX : b > lastX ? lastX : b;
		cwx[i] = w;
	}
	hrow_cache hc = { P, iw, cols, cx0, cx1, cwx, { -1, -1 }, { ibuf + 3 * cols, ibuf + 7 * cols }, 0 };
	for (int j = 0; j < nv; j++) {
		if (!inside(vs[j], sy, sh))
			continue;
		const double v = vs[j] - 0.5, f = floor(v);
		int a = (int)f, b = a + 1, w1 = round_pos((v - f) * 256);
		if (w1 == 256) {
			a++;
			b++;
			w1 = 0;
		}
		a = a < firstY ? firstY : a > lastY ? lastY : a;
		b = b < firstY ? firstY : b > lastY ? lastY : b;
		const int32_t *A = hrow(&hc, a, NULL), *B = w1 && b != a ? hrow(&hc, b, A) : A;
		const int32_t w0 = 256 - w1;
		for (int i = 0, o = 0; i < cols; i++, o += 4) {
			const uint32_t r = (uint32_t)(A[o] * w0 + B[o] * w1 + 32768) >> 16;
			const uint32_t g = (uint32_t)(A[o + 1] * w0 + B[o + 1] * w1 + 32768) >> 16;
			const uint32_t bb = (uint32_t)(A[o + 2] * w0 + B[o + 2] * w1 + 32768) >> 16;
			const uint32_t al = (uint32_t)(A[o + 3] * w0 + B[o + 3] * w1 + 32768) >> 16;
			row[i] = r | (g << 8) | (bb << 16) | (al << 24);
		}
		store_row(st, by0 + j, bx0 + i0, cols, row, mode, alpha);
	}
out:
	free(us);
	free(vs);
	free(row);
	free(ibuf);
}

/* ---- polygons ------------------------------------------------------------------------------ */

typedef struct { double *p; int n; int closed; } poly;   /* n doubles (x, y pairs) */
typedef struct { poly *v; int n, cap; } poly_list;

static double *poly_push(poly_list *pl, int n, int closed)
{
	if (pl->n == pl->cap) {
		int cap = pl->cap ? pl->cap * 2 : 16;
		poly *v = realloc(pl->v, cap * sizeof(*v));
		if (!v)
			objc_fatal("cg: out of memory (polygons)");
		pl->v = v;
		pl->cap = cap;
	}
	poly *p = &pl->v[pl->n++];
	p->p = malloc((n ? n : 1) * sizeof(double));
	if (!p->p)
		objc_fatal("cg: out of memory (polygons)");
	p->n = n;
	p->closed = closed;
	return p->p;
}

static void poly_list_free(poly_list *pl)
{
	for (int i = 0; i < pl->n; i++)
		free(pl->v[i].p);
	free(pl->v);
	pl->v = NULL;
	pl->n = pl->cap = 0;
}

/* signed area of a polygon */
static double poly_area(const double *p, int n)
{
	double s = 0;
	for (int i = 0; i < n; i += 2) {
		const int j = i + 2 < n ? i + 2 : 0;
		s += p[i] * p[j + 1] - p[j] * p[i + 1];
	}
	return s / 2;
}

/* polygons of the same orientation, so overlapping parts add up (union) */
static void push_oriented(poly_list *pl, const double *p, int n)
{
	double *q = poly_push(pl, n, 1);
	if (poly_area(p, n) >= 0) {
		memcpy(q, p, n * sizeof(double));
		return;
	}
	for (int i = n - 2, o = 0; i >= 0; i -= 2) {
		q[o++] = p[i];
		q[o++] = p[i + 1];
	}
}

/* ---- exact-area coverage rasterizer (signed area accumulation, nonzero-like via
 * |winding| clamped to 1). Coordinates are memory pixels: x right, y down. ---- */

typedef struct {
	int w, h, stride;
	float *a;
} raster;

static int raster_init(raster *R, int w, int h)
{
	R->w = w;
	R->h = h;
	R->stride = w + 2;
	R->a = calloc((size_t)R->stride * h + 2, sizeof(float));
	return R->a != NULL;
}

static void raster_edge(raster *R, double px0, double py0, double px1, double py1)
{
	double dir = 1, ax = px0, ay = py0, bx = px1, by = py1;
	if (ay > by) {
		dir = -1;
		ax = px1; ay = py1; bx = px0; by = py0;
	}
	if (ay >= R->h || by <= 0)   /* no row of the box (the loop below would not run; keeps the int casts in range) */
		return;
	const double dxdy = (bx - ax) / (by - ay);
	double x = ax;
	double yi = floor(ay);
	if (yi < 0) {
		x -= ay * dxdy;
		yi = 0;
	}
	const double yend = fmin(R->h, ceil(by));
	float *A = R->a;
	const int S = R->stride;
	for (int y = (int)yi; y < yend; y++) {
		const size_t ls = (size_t)y * S;
		const double dy = fmin(y + 1, by) - fmax(y, ay);
		const double xnext = x + dxdy * dy;
		const double d = dy * dir;
		const double lo = x < xnext ? x : xnext, hi = x < xnext ? xnext : x;
		const double lof = floor(lo);
		const int loi = (int)lof;
		const double hic = ceil(hi);
		const int hii = (int)hic;
		if (hii <= loi + 1) {
			const double xmf = 0.5 * (x + xnext) - lof;
			A[ls + loi] += d - d * xmf;
			A[ls + loi + 1] += d * xmf;
		} else {
			const double s = 1 / (hi - lo);
			const double x0f = lo - lof;
			const double a0 = 0.5 * s * (1 - x0f) * (1 - x0f);
			const double x1f = hi - hic + 1;
			const double am = 0.5 * s * x1f * x1f;
			A[ls + loi] += d * a0;
			if (hii == loi + 2) {
				A[ls + loi + 1] += d * (1 - a0 - am);
			} else {
				const double a1 = s * (1.5 - x0f);
				A[ls + loi + 1] += d * (a1 - a0);
				for (int xi = loi + 2; xi < hii - 1; xi++)
					A[ls + xi] += d * s;
				const double a2 = a1 + (hii - loi - 3) * s;
				A[ls + hii - 1] += d * (1 - a2 - am);
			}
			A[ls + hii] += d * am;
		}
		x = xnext;
	}
}

/* one polygon edge, split at the left and right borders so clamping x keeps exact areas */
static void raster_line(raster *R, double x0, double y0, double x1, double y1)
{
	if (y0 == y1 || !isfinite(x0 + y0 + x1 + y1))
		return;
	const double w = R->w;
	if ((x0 < 0) != (x1 < 0) && x0 != x1) {
		const double ym = y0 + (y1 - y0) * (0 - x0) / (x1 - x0);
		raster_line(R, x0, y0, 0, ym);
		raster_line(R, 0, ym, x1, y1);
		return;
	}
	if ((x0 > w) != (x1 > w) && x0 != x1) {
		const double ym = y0 + (y1 - y0) * (w - x0) / (x1 - x0);
		raster_line(R, x0, y0, w, ym);
		raster_line(R, w, ym, x1, y1);
		return;
	}
	if (x0 < 0)
		x0 = 0;
	else if (x0 > w)
		x0 = w;
	if (x1 < 0)
		x1 = 0;
	else if (x1 > w)
		x1 = w;
	raster_edge(R, x0, y0, x1, y1);
}

/* closed polygon, shifted by (-ox, -oy) */
static void raster_poly(raster *R, const double *p, int n, double ox, double oy)
{
	if (n < 6)
		return;
	for (int i = 0; i < n; i += 2) {
		const int j = i + 2 < n ? i + 2 : 0;
		raster_line(R, p[i] - ox, p[i + 1] - oy, p[j] - ox, p[j + 1] - oy);
	}
}

static uint8_t *raster_mask(raster *R)
{
	uint8_t *out = malloc((size_t)R->w * R->h);
	if (!out)
		return NULL;
	for (int y = 0; y < R->h; y++) {
		double acc = 0;
		const float *a = R->a + (size_t)y * R->stride;
		uint8_t *o = out + (size_t)y * R->w;
		for (int x = 0; x < R->w; x++) {
			acc += a[x];
			const double v = acc < 0 ? -acc : acc;
			o[x] = v >= 1 ? 255 : (uint8_t)round_pos(v * 255);
		}
	}
	return out;
}

/* ---- stroke outline polygons of polylines (memory coordinates).
 * cap: 0 butt, 1 round, 2 square; join: 0 miter (bevel past the limit), 1 round, 2 bevel. ---- */

static void push_disc(poly_list *out, double x, double y, double hw)
{
	double d[32];
	for (int i = 0; i < 16; i++) {
		const double t = i * M_PI / 8;
		d[i * 2] = x + cos(t) * hw;
		d[i * 2 + 1] = y + sin(t) * hw;
	}
	push_oriented(out, d, 32);
}

static void join_at(poly_list *out, const double *p, const double *tan, int v, int s0, int s1, double hw,
                    double miter_limit, int join)
{
	const double x = p[v * 2], y = p[v * 2 + 1];
	const double t0x = tan[s0 * 2], t0y = tan[s0 * 2 + 1], t1x = tan[s1 * 2], t1y = tan[s1 * 2 + 1];
	const double cross = t0x * t1y - t0y * t1x;
	if (fabs(cross) < 1e-12)
		return;
	if (join == 1) {
		push_disc(out, x, y, hw);
		return;
	}
	/* outer offset points: on the side away from the turn */
	const double sgn = cross > 0 ? -1 : 1;
	const double ax = x + sgn * -t0y * hw, ay = y + sgn * t0x * hw, bx = x + sgn * -t1y * hw, by = y + sgn * t1x * hw;
	const double cos_t = fmax(-1, fmin(1, -(t0x * t1x + t0y * t1y)));   /* angle between the segments */
	const double miter = 1 / sin(acos(cos_t) / 2);
	if (join == 0 && miter <= miter_limit) {
		const double mx = (ax + bx) / 2 - x, my = (ay + by) / 2 - y, ml = hypot(mx, my);
		const double q[8] = { x, y, ax, ay, x + mx / ml * hw * miter, y + my / ml * hw * miter, bx, by };
		push_oriented(out, q, 8);
	} else {
		const double q[6] = { x, y, ax, ay, bx, by };
		push_oriented(out, q, 6);
	}
}

static void stroke_polygons(const poly_list *lines, double width, double miter_limit, int cap, int join, poly_list *out)
{
	const double hw = width / 2;
	for (int li = 0; li < lines->n; li++) {
		const poly *ln = &lines->v[li];
		const int closed = ln->closed;
		double *p = malloc((ln->n ? ln->n : 1) * sizeof(double));
		double *tan = malloc((ln->n ? ln->n : 1) * sizeof(double) + 2 * sizeof(double));
		if (!p || !tan)
			objc_fatal("cg: out of memory (stroke)");
		int np = 0;
		for (int i = 0; i < ln->n; i += 2) {   /* drop repeated points */
			if (np && ln->p[i] == p[np - 2] && ln->p[i + 1] == p[np - 1])
				continue;
			p[np++] = ln->p[i];
			p[np++] = ln->p[i + 1];
		}
		if (closed && np > 4 && p[0] == p[np - 2] && p[1] == p[np - 1])
			np -= 2;
		const int n = np >> 1;
		if (n < 2) {
			free(p);
			free(tan);
			continue;
		}
		const int segs = closed ? n : n - 1;
		for (int s = 0; s < segs; s++) {
			const int i = s * 2, j = ((s + 1) % n) * 2;
			double dx = p[j] - p[i], dy = p[j + 1] - p[i + 1];
			const double len = hypot(dx, dy);
			dx /= len;
			dy /= len;
			tan[s * 2] = dx;
			tan[s * 2 + 1] = dy;
			double ax = p[i], ay = p[i + 1], bx = p[j], by = p[j + 1];
			if (!closed && cap == 2) {
				if (s == 0) {
					ax -= dx * hw;
					ay -= dy * hw;
				}
				if (s == segs - 1) {
					bx += dx * hw;
					by += dy * hw;
				}
			}
			const double nx = -dy * hw, ny = dx * hw;
			const double q[8] = { ax + nx, ay + ny, bx + nx, by + ny, bx - nx, by - ny, ax - nx, ay - ny };
			push_oriented(out, q, 8);
		}
		if (!closed && cap == 1) {
			push_disc(out, p[0], p[1], hw);
			push_disc(out, p[(n - 1) * 2], p[(n - 1) * 2 + 1], hw);
		}
		/* joins at vertex v between segments s0 (into v) and s1 (out of v) */
		for (int v = 1; v < n - 1; v++)
			join_at(out, p, tan, v, v - 1, v, hw, miter_limit, join);
		if (closed) {
			join_at(out, p, tan, 0, segs - 1, 0, hw, miter_limit, join);
			if (n > 2)
				join_at(out, p, tan, n - 1, n - 2, n - 1, hw, miter_limit, join);
		}
		free(p);
		free(tan);
	}
}

/* ---- paths (device coordinates) --------------------------------------------------------- */

static void dev(const cg_ctx *st, double x, double y, double *ox, double *oy)
{
	const CGAffineTransform t = st->gs.ctm;
	*ox = t.a * x + t.c * y + t.tx;
	*oy = t.b * x + t.d * y + t.ty;
}

static void sub_add(cg_subpath *sp, double x, double y)
{
	if (sp->n + 2 > sp->cap) {
		int cap = sp->cap ? sp->cap * 2 : 16;
		double *p = realloc(sp->pts, cap * sizeof(double));
		if (!p)
			objc_fatal("cg: out of memory (path)");
		sp->pts = p;
		sp->cap = cap;
	}
	sp->pts[sp->n++] = x;
	sp->pts[sp->n++] = y;
}

static cg_subpath *sub_new(cg_ctx *st)
{
	if (st->npath == st->cap_path) {
		int cap = st->cap_path ? st->cap_path * 2 : 8;
		cg_subpath *p = realloc(st->path, cap * sizeof(*p));
		if (!p)
			objc_fatal("cg: out of memory (path)");
		st->path = p;
		st->cap_path = cap;
	}
	cg_subpath *sp = &st->path[st->npath++];
	memset(sp, 0, sizeof(*sp));
	return sp;
}

static void clear_path(cg_ctx *st)
{
	for (int i = 0; i < st->npath; i++)
		free(st->path[i].pts);
	st->npath = 0;
	st->has_cur = 0;
}

static void move_to(cg_ctx *st, double x, double y)
{
	double dx, dy;
	dev(st, x, y, &dx, &dy);
	sub_add(sub_new(st), dx, dy);
	st->cur[0] = dx;
	st->cur[1] = dy;
	st->has_cur = 1;
}

static void line_to(cg_ctx *st, double x, double y)
{
	if (!st->has_cur || !st->npath) {
		objc_warn_once("cg:nocur", "cg: CGContextAddLineToPoint: no current point");
		return;
	}
	double dx, dy;
	dev(st, x, y, &dx, &dy);
	if (st->path[st->npath - 1].closed)
		sub_add(sub_new(st), st->cur[0], st->cur[1]);
	sub_add(&st->path[st->npath - 1], dx, dy);
	st->cur[0] = dx;
	st->cur[1] = dy;
}

static void close_path(cg_ctx *st)
{
	if (!st->npath)
		return;
	cg_subpath *sp = &st->path[st->npath - 1];
	if (sp->closed)
		return;
	sp->closed = 1;
	st->cur[0] = sp->pts[0];
	st->cur[1] = sp->pts[1];
}

static void add_rect(cg_ctx *st, CGRect r)
{
	const float x = r.origin.x, y = r.origin.y, w = r.size.width, h = r.size.height;
	move_to(st, x, y);
	line_to(st, (float)(x + w), y);
	line_to(st, (float)(x + w), (float)(y + h));
	line_to(st, x, (float)(y + h));
	close_path(st);
}

/* PostScript arct: tangent arc from the current point through (x1, y1) towards (x2, y2) */
static void arc_to_point(cg_ctx *st, double x1, double y1, double x2, double y2, double radius)
{
	if (!st->has_cur) {
		objc_warn_once("cg:nocur-arc", "cg: CGContextAddArcToPoint: no current point");
		return;
	}
	double inv[6];
	if (!cg_invert(st->gs.ctm, inv))
		return;
	const double x0 = inv[0] * st->cur[0] + inv[2] * st->cur[1] + inv[4];
	const double y0 = inv[1] * st->cur[0] + inv[3] * st->cur[1] + inv[5];
	double v1x = x0 - x1, v1y = y0 - y1, v2x = x2 - x1, v2y = y2 - y1;
	const double l1 = hypot(v1x, v1y), l2 = hypot(v2x, v2y);
	const double cross = v1x * v2y - v1y * v2x;
	if (!(radius > 0) || l1 == 0 || l2 == 0 || fabs(cross) < 1e-9 * l1 * l2) {
		line_to(st, x1, y1);
		return;
	}
	v1x /= l1;
	v1y /= l1;
	v2x /= l2;
	v2y /= l2;
	const double theta = acos(fmax(-1, fmin(1, v1x * v2x + v1y * v2y)));
	const double dist = radius / tan(theta / 2);
	const double t1x = x1 + v1x * dist, t1y = y1 + v1y * dist, t2x = x1 + v2x * dist, t2y = y1 + v2y * dist;
	double bx = v1x + v2x, by = v1y + v2y;
	const double bl = hypot(bx, by);
	bx /= bl;
	by /= bl;
	const double cd = radius / sin(theta / 2), cx = x1 + bx * cd, cy = y1 + by * cd;
	line_to(st, t1x, t1y);
	const double a0 = atan2(t1y - cy, t1x - cx);
	double da = atan2(t2y - cy, t2x - cx) - a0;
	while (da > M_PI)
		da -= 2 * M_PI;
	while (da < -M_PI)
		da += 2 * M_PI;
	const CGAffineTransform t = st->gs.ctm;
	const double sc = sqrt(fabs((double)t.a * t.d - (double)t.b * t.c)) * radius;
	const double k = fmax(2, ceil(fabs(da) / (2 * acos(fmax(0, 1 - 0.1 / fmax(sc, 0.2))))));
	for (int i = 1; i <= (int)k; i++) {
		const double a = a0 + da * i / k;
		line_to(st, cx + cos(a) * radius, cy + sin(a) * radius);
	}
}

typedef struct { double width, miter_limit; int cap, join; } stroke_params;
typedef struct { uint8_t *mask; int x, y, w, h; } raster_result;

/* Coverage of device-space polygons (fill) or polylines (stroke) over a memory box. */
static int rasterize(cg_ctx *st, const poly_list *polys, const stroke_params *stroke, raster_result *res)
{
	const double H = st->h;
	poly_list mem = { 0 };
	for (int i = 0; i < polys->n; i++) {
		double *q = poly_push(&mem, polys->v[i].n, polys->v[i].closed);
		for (int k = 0; k < polys->v[i].n; k++)
			q[k] = k & 1 ? H - polys->v[i].p[k] : polys->v[i].p[k];
	}
	const double pad = stroke ? stroke->width / 2 * (stroke->join == 0 ? stroke->miter_limit : 1.5) + 1 : 1;
	double x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
	for (int i = 0; i < mem.n; i++)
		for (int k = 0; k < mem.v[i].n; k += 2) {
			const double px = mem.v[i].p[k], py = mem.v[i].p[k + 1];
			if (px < x0)
				x0 = px;
			if (px > x1)
				x1 = px;
			if (py < y0)
				y0 = py;
			if (py > y1)
				y1 = py;
		}
	int box[4], ok = 0;
	if (clip_box(st, x0 - pad, y0 - pad, x1 + pad, y1 + pad, box)) {
		const int w = box[2] - box[0], h = box[3] - box[1];
		raster R;
		if (raster_init(&R, w, h)) {
			if (stroke) {
				poly_list outl = { 0 };
				stroke_polygons(&mem, stroke->width, stroke->miter_limit, stroke->cap, stroke->join, &outl);
				for (int i = 0; i < outl.n; i++)
					raster_poly(&R, outl.v[i].p, outl.v[i].n, box[0], box[1]);
				poly_list_free(&outl);
			} else {
				for (int i = 0; i < mem.n; i++)
					raster_poly(&R, mem.v[i].p, mem.v[i].n, box[0], box[1]);
			}
			res->mask = raster_mask(&R);
			res->x = box[0];
			res->y = box[1];
			res->w = w;
			res->h = h;
			ok = res->mask != NULL;
			free(R.a);
		}
	}
	poly_list_free(&mem);
	return ok;
}

static void fill_polys(cg_ctx *st, const poly_list *polys, const cg_color *color, int mode)
{
	raster_result r;
	if (rasterize(st, polys, NULL, &r)) {
		cg_fill_mask(st, r.mask, r.x, r.y, r.w, r.h, color, mode);
		free(r.mask);
	}
}

static void stroke_polys(cg_ctx *st, const poly_list *polys)
{
	const CGAffineTransform t = st->gs.ctm;
	const cg_gstate *gs = &st->gs;
	const double width = gs->line_width * sqrt(fabs((double)t.a * t.d - (double)t.b * t.c));
	if (!(width > 0))
		return;
	const stroke_params sp = { width, gs->miter_limit, gs->line_cap, gs->line_join };
	raster_result r;
	if (rasterize(st, polys, &sp, &r)) {
		cg_fill_mask(st, r.mask, r.x, r.y, r.w, r.h, &st->gs.stroke, st->gs.blend);
		free(r.mask);
	}
}

/* the current path as polygons (borrowed points) */
static void path_polys(cg_ctx *st, poly_list *pl)
{
	pl->v = malloc((st->npath ? st->npath : 1) * sizeof(poly));
	if (!pl->v)
		objc_fatal("cg: out of memory (path)");
	pl->n = pl->cap = st->npath;
	for (int i = 0; i < st->npath; i++) {
		pl->v[i].p = st->path[i].pts;
		pl->v[i].n = st->path[i].n;
		pl->v[i].closed = st->path[i].closed;
	}
}

/* device polygon of a user-space rectangle */
static void rect_poly(cg_ctx *st, CGRect rect, double q[8])
{
	const CGRect r = standardize(rect);
	const double x = r.origin.x, y = r.origin.y, w = r.size.width, h = r.size.height;
	dev(st, x, y, &q[0], &q[1]);
	dev(st, x + w, y, &q[2], &q[3]);
	dev(st, x + w, y + h, &q[4], &q[5]);
	dev(st, x, y + h, &q[6], &q[7]);
}

static void fill_rect(cg_ctx *st, CGRect rect, const cg_color *color, int mode)
{
	double q[8];
	rect_poly(st, rect, q);
	poly one = { q, 8, 1 };
	poly_list pl = { &one, 1, 1 };
	fill_polys(st, &pl, color, mode);
}

/* ---- bitmap contexts -------------------------------------------------------------------- */

static void context_free(void *p)
{
	cg_ctx *st = p;
	if (st->owns)
		free(st->data);
	clear_path(st);
	free(st->path);
	free(st->stack);
	free(st);
}

id cg_bitmap_context_create(void *data, uint32_t w, uint32_t h, uint32_t bpc, uint32_t bpr, id space, uint32_t info)
{
	int model = CG_MODEL_NONE;
	if (space) {
		model = cg_space_model(space);
		if (model < 0) {
			char key[48];
			snprintf(key, sizeof(key), "cg:cs:%08x", (unsigned)space);
			objc_warn_once(key, "cg: CGBitmapContextCreate: 0x%08x not a color space", (unsigned)space);
			return 0;
		}
	}
	cg_layout L;
	const int ok = pixel_layout(model, bpc, info, &L);
	char desc[160];
	snprintf(desc, sizeof(desc), "%u integer bits/component; %ux%u; %s color space; bitmapInfo 0x%x", (unsigned)bpc,
	         (unsigned)w, (unsigned)h, model == CG_MODEL_RGB ? "rgb" : model == CG_MODEL_GRAY ? "gray" : "null",
	         (unsigned)info);
	if (!ok || !w || !h || w > 0x7fff || h > 0x7fff) {
		tlog("cg: CGBitmapContextCreate: unsupported parameter combination: %s", desc);
		return 0;
	}
	const uint32_t min = w * L.bpp;
	if (bpr == 0)
		bpr = data ? min : (min + 15) & ~15u;
	if (bpr < min || bpr > 0x7fffffffu / h) {
		tlog("cg: CGBitmapContextCreate: invalid data bytes/row, min %u for %s", (unsigned)min, desc);
		return 0;
	}
	int owns = 0;
	if (!data) {
		data = calloc((size_t)bpr * h, 1);
		if (!data)
			return 0;
		owns = 1;
	}
	cg_ctx *st = calloc(1, sizeof(*st));
	if (!st) {
		if (owns)
			free(data);
		return 0;
	}
	id o = objc_alloc(CLS("CGContext"));
	st->obj = o;
	st->data = data;
	st->w = (int)w;
	st->h = (int)h;
	st->bpc = (int)bpc;
	st->bpr = (int)bpr;
	st->info = info;
	st->L = L;
	st->model = model;
	st->space = objc_retain(space);
	st->owns = owns;
	gstate_init(&st->gs, model ? model : CG_MODEL_GRAY);
	objc_set_state(o, st, context_free);
	return o;
}

/* CGBitmapContextCreateImage: a copy of the bitmap (+1) */
id cg_image_create_from_context(id ctx)
{
	cg_ctx *st = cg_context(ctx);
	if (!st)
		return 0;
	const int w = st->w, h = st->h;
	const cg_layout *L = &st->L;
	uint8_t *out = calloc((size_t)w * h * 4, 1);
	if (!out)
		return 0;
	for (int y = 0; y < h; y++) {
		const uint8_t *p = st->data + (size_t)y * st->bpr;
		uint8_t *o = out + (size_t)y * w * 4;
		for (int x = 0; x < w; x++, p += L->bpp, o += 4) {
			if (L->kind == CG_KIND_RGB) {
				o[0] = p[L->r];
				o[1] = p[L->g];
				o[2] = p[L->b];
				o[3] = L->skip ? 255 : p[L->a];
			} else if (L->kind == CG_KIND_GRAY) {
				o[0] = o[1] = o[2] = p[0];
				o[3] = 255;
			} else {
				o[3] = p[0];
			}
		}
	}
	const int alpha = L->kind == CG_KIND_ALPHA || (L->kind == CG_KIND_RGB && !L->skip);
	return cg_image_create(w, h, alpha ? NULL : out, out, alpha, L->kind == CG_KIND_GRAY,
	                       L->kind == CG_KIND_GRAY ? CG_ALPHA_NONE : (int)(st->info & CG_ALPHA_MASK));
}

/* ---- the HLE classes ----------------------------------------------------------------------- */

void cg_m_context_dealloc(id self, SEL _cmd)
{
	cg_ctx *st = objc_state(self);
	if (st && st->space) {
		id space = st->space;
		st->space = 0;
		objc_release(space);
	}
	SUPER("CGContext", self, _cmd);
}

id cg_m_context_description(id self, SEL _cmd)
{
	(void)_cmd;
	cg_ctx *st = cg_context(self);
	char buf[160];
	if (st)
		snprintf(buf, sizeof(buf), "<CGContext 0x%08x> (bitmap %dx%d, %s, info 0x%x)", (unsigned)self, st->w, st->h,
		         st->model == CG_MODEL_RGB ? "rgb" : st->model == CG_MODEL_GRAY ? "gray" : "alpha", (unsigned)st->info);
	else
		snprintf(buf, sizeof(buf), "<CGContext 0x%08x>", (unsigned)self);
	return nsstr(buf);
}

id cg_m_image_description(id self, SEL _cmd)
{
	(void)_cmd;
	cg_image *s = cg_image_of(self);
	char buf[96];
	if (s)
		snprintf(buf, sizeof(buf), "<CGImage 0x%08x> (%dx%d)", (unsigned)self, s->w, s->h);
	else
		snprintf(buf, sizeof(buf), "<CGImage 0x%08x> (?)", (unsigned)self);
	return nsstr(buf);
}

id cg_m_space_description(id self, SEL _cmd)
{
	(void)_cmd;
	char buf[96];
	snprintf(buf, sizeof(buf), "<CGColorSpace 0x%08x> (kCGColorSpaceDevice%s)", (unsigned)self,
	         cg_space_model(self) == CG_MODEL_GRAY ? "Gray" : "RGB");
	return nsstr(buf);
}

/* ---- guest entry points ------------------------------------------------------------------ */

static cg_ctx *ctx_of(const char *name, id c)
{
	cg_ctx *st = cg_context(c);
	if (!st && c) {
		char key[80];
		snprintf(key, sizeof(key), "cg:%s:%08x", name, (unsigned)c);
		objc_warn_once(key, "cg: %s: invalid context 0x%08x", name, (unsigned)c);
	}
	return st;
}

id hle_CGColorSpaceCreateDeviceRGB(void) { return cg_color_space_create(CG_MODEL_RGB); }
id hle_CGColorSpaceCreateDeviceGray(void) { return cg_color_space_create(CG_MODEL_GRAY); }

void hle_CGColorSpaceRelease(id cs)
{
	if (cs)
		objc_release(cs);
}

size_t hle_CGImageGetWidth(id image)
{
	cg_image *s = cg_image_of(image);
	return s ? (size_t)s->w : 0;
}

size_t hle_CGImageGetHeight(id image)
{
	cg_image *s = cg_image_of(image);
	return s ? (size_t)s->h : 0;
}

id hle_CGBitmapContextCreate(void *data, size_t w, size_t h, size_t bpc, size_t bpr, id space, unsigned int info)
{
	return cg_bitmap_context_create(data, w, h, bpc, bpr, space, info);
}

void hle_CGContextRelease(id c)
{
	if (c)
		objc_release(c);
}

void hle_CGContextSaveGState(id c)
{
	cg_ctx *s = ctx_of("CGContextSaveGState", c);
	if (s)
		cg_gsave(s);
}

void hle_CGContextRestoreGState(id c)
{
	cg_ctx *s = ctx_of("CGContextRestoreGState", c);
	if (s)
		cg_grestore(s);
}

void hle_CGContextTranslateCTM(id c, float x, float y)
{
	cg_ctx *s = ctx_of("CGContextTranslateCTM", c);
	if (s)
		s->gs.ctm = cg_translate(s->gs.ctm, x, y);
}

void hle_CGContextScaleCTM(id c, float sx, float sy)
{
	cg_ctx *s = ctx_of("CGContextScaleCTM", c);
	if (s)
		s->gs.ctm = cg_scale(s->gs.ctm, sx, sy);
}

void hle_CGContextSetBlendMode(id c, int mode)
{
	cg_ctx *s = ctx_of("CGContextSetBlendMode", c);
	if (!s)
		return;
	if (!supported_blend(mode))
		warn_blend(mode);
	s->gs.blend = mode;
}

void hle_CGContextSetLineWidth(id c, float w)
{
	cg_ctx *s = ctx_of("CGContextSetLineWidth", c);
	if (s)
		s->gs.line_width = w;
}

void hle_CGContextSetGrayFillColor(id c, float gray, float alpha)
{
	cg_ctx *s = ctx_of("CGContextSetGrayFillColor", c);
	if (s) {
		const float comps[2] = { gray, alpha };
		s->gs.fill = color_from(CG_MODEL_GRAY, comps);
	}
}

void hle_CGContextSetRGBStrokeColor(id c, float r, float g, float b, float a)
{
	cg_ctx *s = ctx_of("CGContextSetRGBStrokeColor", c);
	if (s) {
		const float comps[4] = { r, g, b, a };
		s->gs.stroke = color_from(CG_MODEL_RGB, comps);
	}
}

/* components in the current fill / stroke color space, plus alpha (the context's own space by default) */
static void set_color_components(cg_color *col, const float *p)
{
	float comps[4];
	memcpy(comps, p, (col->model == CG_MODEL_RGB ? 4 : 2) * sizeof(float));
	*col = color_from(col->model == CG_MODEL_RGB ? CG_MODEL_RGB : CG_MODEL_GRAY, comps);
}

void hle_CGContextSetFillColor(id c, void *components)
{
	cg_ctx *s = ctx_of("CGContextSetFillColor", c);
	if (s && components)
		set_color_components(&s->gs.fill, components);
}

void hle_CGContextSetStrokeColor(id c, void *components)
{
	cg_ctx *s = ctx_of("CGContextSetStrokeColor", c);
	if (s && components)
		set_color_components(&s->gs.stroke, components);
}

void hle_CGContextSetStrokeColorSpace(id c, id cs)
{
	cg_ctx *s = ctx_of("CGContextSetStrokeColorSpace", c);
	const int model = cg_space_model(cs);
	if (s && model >= 0)
		s->gs.stroke = initial_color(model);   /* opaque black in the new space */
}

void hle_CGContextBeginPath(id c)
{
	cg_ctx *s = ctx_of("CGContextBeginPath", c);
	if (s)
		clear_path(s);
}

void hle_CGContextMoveToPoint(id c, float x, float y)
{
	cg_ctx *s = ctx_of("CGContextMoveToPoint", c);
	if (s)
		move_to(s, x, y);
}

void hle_CGContextAddLineToPoint(id c, float x, float y)
{
	cg_ctx *s = ctx_of("CGContextAddLineToPoint", c);
	if (s)
		line_to(s, x, y);
}

void hle_CGContextAddRect(id c, CGRect r)
{
	cg_ctx *s = ctx_of("CGContextAddRect", c);
	if (s)
		add_rect(s, r);
}

void hle_CGContextAddArcToPoint(id c, float x1, float y1, float x2, float y2, float radius)
{
	cg_ctx *s = ctx_of("CGContextAddArcToPoint", c);
	if (s)
		arc_to_point(s, x1, y1, x2, y2, radius);
}

void hle_CGContextClosePath(id c)
{
	cg_ctx *s = ctx_of("CGContextClosePath", c);
	if (s)
		close_path(s);
}

void hle_CGContextFillPath(id c)
{
	cg_ctx *s = ctx_of("CGContextFillPath", c);
	if (!s)
		return;
	if (s->npath) {
		poly_list pl;
		path_polys(s, &pl);
		fill_polys(s, &pl, &s->gs.fill, s->gs.blend);
		free(pl.v);
	}
	clear_path(s);
}

void hle_CGContextStrokePath(id c)
{
	cg_ctx *s = ctx_of("CGContextStrokePath", c);
	if (!s)
		return;
	if (s->npath) {
		poly_list pl;
		path_polys(s, &pl);
		stroke_polys(s, &pl);
		free(pl.v);
	}
	clear_path(s);
}

void hle_CGContextStrokeLineSegments(id c, void *points, size_t count)
{
	cg_ctx *s = ctx_of("CGContextStrokeLineSegments", c);
	if (!s || !points)
		return;
	const float *pt = points;
	poly_list pl = { 0 };
	for (size_t i = 0; i + 1 < count; i += 2) {
		double *q = poly_push(&pl, 4, 0);
		dev(s, pt[i * 2], pt[i * 2 + 1], &q[0], &q[1]);
		dev(s, pt[i * 2 + 2], pt[i * 2 + 3], &q[2], &q[3]);
	}
	if (pl.n)
		stroke_polys(s, &pl);
	poly_list_free(&pl);
}

void hle_CGContextFillRect(id c, CGRect r)
{
	cg_ctx *s = ctx_of("CGContextFillRect", c);
	if (s)
		fill_rect(s, r, &s->gs.fill, s->gs.blend);
}

void hle_CGContextClearRect(id c, CGRect r)
{
	cg_ctx *s = ctx_of("CGContextClearRect", c);
	if (s) {
		cg_color clear = initial_color(CG_MODEL_GRAY);   /* {gray 0, r g b 0, a 1} */
		fill_rect(s, r, &clear, CG_BLEND_CLEAR);
	}
}

void hle_CGContextDrawImage(id c, CGRect r, id image)
{
	cg_ctx *s = ctx_of("CGContextDrawImage", c);
	if (!s)
		return;
	cg_image *is = cg_image_of(image);
	if (!is) {
		if (image) {
			char key[48];
			snprintf(key, sizeof(key), "cg:img:%08x", (unsigned)image);
			objc_warn_once(key, "cg: CGContextDrawImage: invalid image 0x%08x", (unsigned)image);
		}
		return;
	}
	const double rect[4] = { r.origin.x, r.origin.y, r.size.width, r.size.height };
	cg_draw_image(s, rect, is, NULL);
}

/* ---- C API for other modules (UIColor -set, view drawing) ---- */

void cg_set_fill_rgba(id ctx, float r, float g, float b, float a)
{
	cg_ctx *s = cg_context(ctx);
	if (s) {
		const float comps[4] = { r, g, b, a };
		s->gs.fill = color_from(CG_MODEL_RGB, comps);
	}
}

void cg_set_stroke_rgba(id ctx, float r, float g, float b, float a)
{
	cg_ctx *s = cg_context(ctx);
	if (s) {
		const float comps[4] = { r, g, b, a };
		s->gs.stroke = color_from(CG_MODEL_RGB, comps);
	}
}

/* the names uikit/color.c (UIColor -set / -setFill / -setStroke) looks up as weak symbols */
void uikit_cg_set_fill_rgba(uint32_t ctx, float r, float g, float b, float a) { cg_set_fill_rgba(ctx, r, g, b, a); }
void uikit_cg_set_stroke_rgba(uint32_t ctx, float r, float g, float b, float a) { cg_set_stroke_rgba(ctx, r, g, b, a); }

void cg_set_alpha(id ctx, float a)
{
	cg_ctx *s = cg_context(ctx);
	if (s)
		s->gs.alpha = clamp01(a);
}

void cg_concat_ctm(id ctx, CGAffineTransform t)
{
	cg_ctx *s = cg_context(ctx);
	if (s)
		s->gs.ctm = cg_concat(t, s->gs.ctm);
}

CGAffineTransform cg_get_ctm(id ctx)
{
	cg_ctx *s = cg_context(ctx);
	return s ? s->gs.ctm : CG_IDENTITY;
}

/* CGContextClipToRect (clipped to rectangle bounding box) */
void cg_clip_to_rect(id ctx, CGRect r)
{
	cg_ctx *s = cg_context(ctx);
	if (!s)
		return;
	const CGRect q = standardize(r);
	const double x = q.origin.x, y = q.origin.y, w = q.size.width, h = q.size.height;
	const double pts[8] = { x, y, x + w, y, x + w, y + h, x, y + h };
	int b[4];
	if (cg_box_of(s, pts, 4, b))
		memcpy(s->gs.clip, b, sizeof(b));
	else
		memset(s->gs.clip, 0, sizeof(s->gs.clip));
	s->gs.has_clip = 1;
}

/* ---- MarvelCap2Us: PNG files through CGDataProvider ------------------------------- */

/* PNG files decoded ahead (cg_png_ahead): read, decoded and premultiplied (as
 * the texture loader draws them, FUN_00210860) on a thread below the game's,
 * so that a CGImageCreateWithPNGDataProvider of one of them later only takes
 * the pixels. A slot is queued, then busy on the thread, then done. Taking a
 * done one frees the slot (the pixels go to the CGImage); a queued one is left
 * to the taker, who decodes it sooner than the thread would; a busy one is
 * waited for. A busy slot dropped is freed by the thread when it is done. */
#define AHEAD_MAX 16
enum { AHEAD_FREE, AHEAD_QUEUED, AHEAD_BUSY, AHEAD_DONE, AHEAD_DROPPED };

typedef struct {
	char *path;   /* vfs_normalize'd */
	int state, ok;
	img_image img;
} ahead_slot;

static ahead_slot ahead[AHEAD_MAX];
static SceKernelLwMutexWork ahead_lock __attribute__((aligned(8)));
static int ahead_inited, ahead_running;

static void ahead_free(ahead_slot *s)
{
	free(s->path);
	img_free(&s->img);
	memset(s, 0, sizeof(*s));
}

/* a queued, busy or done slot for the normalized path, or NULL (the lock held) */
static ahead_slot *ahead_find(const char *norm)
{
	for (int i = 0; i < AHEAD_MAX; i++) {
		const int st = ahead[i].state;
		if ((st == AHEAD_QUEUED || st == AHEAD_BUSY || st == AHEAD_DONE) && strcmp(ahead[i].path, norm) == 0)
			return &ahead[i];
	}
	return NULL;
}

static int ahead_thread(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	const SceUInt64 t0 = sceKernelGetProcessTimeWide();
	int done = 0, ok_n = 0;
	for (;;) {
		sceKernelLockLwMutex(&ahead_lock, 1, NULL);
		ahead_slot *s = NULL;
		for (int i = 0; i < AHEAD_MAX && !s; i++)
			if (ahead[i].state == AHEAD_QUEUED)
				s = &ahead[i];
		if (!s) {
			ahead_running = 0;
			sceKernelUnlockLwMutex(&ahead_lock, 1);
			break;
		}
		s->state = AHEAD_BUSY;
		const char *path = s->path;   /* kept until the slot is done, or dropped and freed below */
		sceKernelUnlockLwMutex(&ahead_lock, 1);

		img_image img = { 0 };
		uint32_t n = 0;
		uint8_t *bytes = vfs_read_all(path, &n);
		char err[128];
		const int ok = bytes && img_decode_png(bytes, n, &img, err, sizeof(err)) == 0;
		free(bytes);
		if (ok && img.has_alpha && !img.premultiplied) {
			uint8_t *p = img.data;
			const uint32_t npx = (uint32_t)img.width * (uint32_t)img.height;
			for (uint32_t i = 0; i < npx; i++)
				st32(p + i * 4, premul_px(ld32(p + i * 4)));
			img.premultiplied = 1;
		}
		done++;
		ok_n += ok;

		sceKernelLockLwMutex(&ahead_lock, 1, NULL);
		if (s->state == AHEAD_DROPPED) {
			img_free(&img);
			ahead_free(s);
		} else {
			s->img = img;
			s->ok = ok;
			s->state = AHEAD_DONE;
		}
		sceKernelUnlockLwMutex(&ahead_lock, 1);
	}
	tlog("cg: PNG decode ahead: %d/%d in %.0f ms", ok_n, done, (sceKernelGetProcessTimeWide() - t0) / 1000.0);
	return sceKernelExitDeleteThread(0);
}

/* every slot but the kept ones (keep[i]) dropped (the lock held) */
static void ahead_drop_locked(const unsigned char *keep)
{
	for (int i = 0; i < AHEAD_MAX; i++) {
		if (keep && keep[i])
			continue;
		if (ahead[i].state == AHEAD_BUSY)
			ahead[i].state = AHEAD_DROPPED;
		else if (ahead[i].state != AHEAD_DROPPED)
			ahead_free(&ahead[i]);
	}
}

void cg_png_ahead(const char *const *paths, int n)
{
	if (!__atomic_load_n(&ahead_inited, __ATOMIC_ACQUIRE)) {
		sceKernelCreateLwMutex(&ahead_lock, "cg_png_ahead", 0, 0, NULL);
		__atomic_store_n(&ahead_inited, 1, __ATOMIC_RELEASE);
	}
	unsigned char keep[AHEAD_MAX] = { 0 };
	int queued = 0;
	sceKernelLockLwMutex(&ahead_lock, 1, NULL);
	for (int k = 0; k < n; k++) {
		char *norm = vfs_normalize(paths[k]);
		ahead_slot *s = norm ? ahead_find(norm) : NULL;
		if (s) {   /* already there (or twice in paths) */
			keep[s - ahead] = 1;
			free(norm);
			continue;
		}
		for (int i = 0; i < AHEAD_MAX && norm && !s; i++)
			if (ahead[i].state == AHEAD_FREE && !keep[i])
				s = &ahead[i];
		if (!s) {
			free(norm);
			continue;
		}
		s->path = norm;
		s->state = AHEAD_QUEUED;
		keep[s - ahead] = 1;
		queued++;
	}
	ahead_drop_locked(keep);
	const int start = queued && !ahead_running;
	if (start)
		ahead_running = 1;
	sceKernelUnlockLwMutex(&ahead_lock, 1);
	if (!start)
		return;
	/* below the game's threads, on the cores away from the PS2 game (core 0) */
	SceUID th = sceKernelCreateThread("png_ahead", ahead_thread, 0xA0, 0x10000, 0,
	                                  SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
	if (th >= 0 && sceKernelStartThread(th, 0, NULL) >= 0)
		return;
	tlog("cg: PNG decode-ahead thread failed 0x%08x", (unsigned)th);
	if (th >= 0)
		sceKernelDeleteThread(th);
	sceKernelLockLwMutex(&ahead_lock, 1, NULL);
	ahead_running = 0;
	ahead_drop_locked(NULL);
	sceKernelUnlockLwMutex(&ahead_lock, 1);
}

void cg_png_ahead_drop(void)
{
	if (!__atomic_load_n(&ahead_inited, __ATOMIC_ACQUIRE))
		return;
	sceKernelLockLwMutex(&ahead_lock, 1, NULL);
	ahead_drop_locked(NULL);
	sceKernelUnlockLwMutex(&ahead_lock, 1);
}

/* 1 when cg_png_ahead has the file (iOS path) queued, busy or done */
static int ahead_has(const char *path)
{
	if (!path || !__atomic_load_n(&ahead_inited, __ATOMIC_ACQUIRE))
		return 0;
	char *norm = vfs_normalize(path);
	if (!norm)
		return 0;
	sceKernelLockLwMutex(&ahead_lock, 1, NULL);
	const int has = ahead_find(norm) != NULL;
	sceKernelUnlockLwMutex(&ahead_lock, 1);
	free(norm);
	return has;
}

/* 1 with the file's decoded pixels in *out (the slot freed), waiting for them
 * when the thread is on it; 0 when the caller reads and decodes it itself */
static int ahead_take(const char *path, img_image *out)
{
	if (!path || !__atomic_load_n(&ahead_inited, __ATOMIC_ACQUIRE))
		return 0;
	char *norm = vfs_normalize(path);
	if (!norm)
		return 0;
	int got = 0;
	sceKernelLockLwMutex(&ahead_lock, 1, NULL);
	ahead_slot *s;
	while ((s = ahead_find(norm)) && s->state == AHEAD_BUSY) {
		sceKernelUnlockLwMutex(&ahead_lock, 1);
		HLE_BLOCKING(sceKernelDelayThread(1000));
		sceKernelLockLwMutex(&ahead_lock, 1, NULL);
	}
	if (s) {
		if (s->state == AHEAD_DONE && s->ok) {
			*out = s->img;
			s->img.data = NULL;
			got = 1;
		}
		ahead_free(s);
	}
	sceKernelUnlockLwMutex(&ahead_lock, 1);
	free(norm);
	return got;
}

/* bytes: the file's, read now; or NULL and path, a file cg_png_ahead has */
typedef struct { uint8_t *bytes; uint32_t n; char *path; } provider_state;

static void provider_free(void *p)
{
	provider_state *st = p;
	free(st->bytes);
	free(st->path);
	free(st);
}

void cg_m_provider_dealloc(id self, SEL _cmd)
{
	objc_set_state(self, NULL, NULL);
	SUPER("CGDataProvider", self, _cmd);
}

CGAffineTransform hle_CGAffineTransformTranslate(CGAffineTransform t, float x, float y) { return cg_translate(t, x, y); }

/* +1: the file's bytes, read now (only file URLs), or later when
 * cg_png_ahead has the file */
id hle_CGDataProviderCreateWithURL(id url)
{
	id path = url ? MSG(url, S("path")) : 0;
	const char *p = path ? nsstr_utf8(path) : NULL;
	uint32_t n = 0;
	char *later = ahead_has(p) ? strdup(p) : NULL;
	uint8_t *bytes = p && !later ? vfs_read_all(p, &n) : NULL;
	if (!bytes && !later) {
		objc_warn_once(p ? p : "cgdp", "cg: CGDataProviderCreateWithURL: cannot read %s", p ? p : "(no path)");
		return 0;
	}
	id obj = objc_alloc(CLS("CGDataProvider"));
	provider_state *st = calloc(1, sizeof(*st));
	st->bytes = bytes;
	st->n = n;
	st->path = later;
	objc_set_state(obj, st, provider_free);
	return obj;
}

void hle_CGDataProviderRelease(id provider) { objc_release(provider); }

id hle_CGImageCreateWithPNGDataProvider(id provider, void *decode, signed char interpolate, int intent)
{
	(void)decode;
	(void)interpolate;
	(void)intent;
	provider_state *st = provider ? objc_state(provider) : NULL;
	if (!st)
		return 0;
	img_image img;
	if (st->path && ahead_take(st->path, &img))
		return cg_image_create_decoded(&img);
	if (st->path && !st->bytes) {   /* not decoded ahead after all: read now */
		st->bytes = vfs_read_all(st->path, &st->n);
		if (!st->bytes) {
			objc_warn_once(st->path, "cg: CGDataProviderCreateWithURL: cannot read %s", st->path);
			return 0;
		}
	}
	char err[128];
	if (img_decode_png(st->bytes, st->n, &img, err, sizeof(err)) < 0) {
		objc_warn_once("cgpng", "cg: CGImageCreateWithPNGDataProvider: %s", err);
		return 0;
	}
	return cg_image_create_decoded(&img);
}

unsigned int hle_CGImageGetAlphaInfo(id image)
{
	cg_image *img = image ? cg_image_of(image) : NULL;
	return img ? img->alpha_info : 0;
}

/* not retained (a Get function): one device RGB space for every image */
id hle_CGImageGetColorSpace(id image)
{
	static id rgb;
	(void)image;
	if (!rgb) {
		rgb = cg_color_space_create(CG_MODEL_RGB);
		objc_make_immortal(rgb);
	}
	return rgb;
}

void hle_CGImageRelease(id image) { objc_release(image); }
