/* OpenGL ES 1.1 HLE over VitaRender (vren_ffp shaders, native auto-batching, 544p/widescreen). */
#include <psp2/kernel/clib.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <vitarender.h>
#include <vren_gl.h>
#include <vren_ffp.h>

#include "sys/hle_lock.h"
#include "gfx.h"             /* SCREEN_W x SCREEN_H: the VitaRender display */
#include "gl/gles.h"
#include "gl/skin.h"
#include "log.h"
#include "uikit/uikit.h"     /* uikit_frame_presented, UIAPP.device_orientation */

/* OpenGL ES 1.1 constants not part of VitaRender's ES 2.0 header */
#ifndef GL_INVALID_FRAMEBUFFER_OPERATION
#define GL_INVALID_FRAMEBUFFER_OPERATION 0x0506
#endif
#ifndef GL_STACK_OVERFLOW
#define GL_STACK_OVERFLOW 0x0503
#endif
#ifndef GL_STACK_UNDERFLOW
#define GL_STACK_UNDERFLOW 0x0504
#endif
#ifndef GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS
#define GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS 0x8CD9
#endif
#ifndef GL_RENDERBUFFER_WIDTH
#define GL_RENDERBUFFER_WIDTH 0x8D42
#endif
#ifndef GL_RENDERBUFFER_HEIGHT
#define GL_RENDERBUFFER_HEIGHT 0x8D43
#endif
#ifndef GL_RENDERBUFFER_INTERNAL_FORMAT
#define GL_RENDERBUFFER_INTERNAL_FORMAT 0x8D44
#endif
#ifndef GL_FIXED
#define GL_FIXED 0x140C
#endif
#ifndef GL_MODELVIEW
#define GL_MODELVIEW 0x1700
#endif
#ifndef GL_PROJECTION
#define GL_PROJECTION 0x1701
#endif
#ifndef GL_TEXTURE
#define GL_TEXTURE 0x1702
#endif
#ifndef GL_VERTEX_ARRAY
#define GL_VERTEX_ARRAY 0x8074
#endif
#ifndef GL_NORMAL_ARRAY
#define GL_NORMAL_ARRAY 0x8075
#endif
#ifndef GL_COLOR_ARRAY
#define GL_COLOR_ARRAY 0x8076
#endif
#ifndef GL_TEXTURE_COORD_ARRAY
#define GL_TEXTURE_COORD_ARRAY 0x8078
#endif
#ifndef GL_ALPHA_TEST
#define GL_ALPHA_TEST 0x0BC0
#endif
#ifndef GL_LIGHTING
#define GL_LIGHTING 0x0B50
#endif
#ifndef GL_FOG
#define GL_FOG 0x0B60
#endif
#ifndef GL_COLOR_MATERIAL
#define GL_COLOR_MATERIAL 0x0B57
#endif
#ifndef GL_NORMALIZE
#define GL_NORMALIZE 0x0BA1
#endif
#ifndef GL_LIGHT0
#define GL_LIGHT0 0x4000
#endif
#ifndef GL_FLAT
#define GL_FLAT 0x1D00
#endif
#ifndef GL_SMOOTH
#define GL_SMOOTH 0x1D01
#endif
#ifndef GL_PERSPECTIVE_CORRECTION_HINT
#define GL_PERSPECTIVE_CORRECTION_HINT 0x0C50
#endif
#ifndef GL_DONT_CARE
#define GL_DONT_CARE 0x1100
#endif
#ifndef GL_FASTEST
#define GL_FASTEST 0x1101
#endif
#ifndef GL_NICEST
#define GL_NICEST 0x1102
#endif
#ifndef GL_AMBIENT
#define GL_AMBIENT 0x1200
#endif
#ifndef GL_DIFFUSE
#define GL_DIFFUSE 0x1201
#endif
#ifndef GL_SPECULAR
#define GL_SPECULAR 0x1202
#endif
#ifndef GL_POSITION
#define GL_POSITION 0x1203
#endif
#ifndef GL_SPOT_DIRECTION
#define GL_SPOT_DIRECTION 0x1204
#endif
#ifndef GL_SPOT_EXPONENT
#define GL_SPOT_EXPONENT 0x1205
#endif
#ifndef GL_SPOT_CUTOFF
#define GL_SPOT_CUTOFF 0x1206
#endif
#ifndef GL_CONSTANT_ATTENUATION
#define GL_CONSTANT_ATTENUATION 0x1207
#endif
#ifndef GL_LINEAR_ATTENUATION
#define GL_LINEAR_ATTENUATION 0x1208
#endif
#ifndef GL_QUADRATIC_ATTENUATION
#define GL_QUADRATIC_ATTENUATION 0x1209
#endif
#ifndef GL_LIGHT_MODEL_TWO_SIDE
#define GL_LIGHT_MODEL_TWO_SIDE 0x0B52
#endif
#ifndef GL_LIGHT_MODEL_AMBIENT
#define GL_LIGHT_MODEL_AMBIENT 0x0B53
#endif
#ifndef GL_EMISSION
#define GL_EMISSION 0x1600
#endif
#ifndef GL_SHININESS
#define GL_SHININESS 0x1601
#endif
#ifndef GL_AMBIENT_AND_DIFFUSE
#define GL_AMBIENT_AND_DIFFUSE 0x1602
#endif
#ifndef GL_EXP
#define GL_EXP 0x0800
#endif
#ifndef GL_EXP2
#define GL_EXP2 0x0801
#endif
#ifndef GL_FOG_DENSITY
#define GL_FOG_DENSITY 0x0B62
#endif
#ifndef GL_FOG_START
#define GL_FOG_START 0x0B63
#endif
#ifndef GL_FOG_END
#define GL_FOG_END 0x0B64
#endif
#ifndef GL_FOG_MODE
#define GL_FOG_MODE 0x0B65
#endif
#ifndef GL_FOG_COLOR
#define GL_FOG_COLOR 0x0B66
#endif
#ifndef GL_TEXTURE_ENV
#define GL_TEXTURE_ENV 0x2300
#endif
#ifndef GL_TEXTURE_ENV_MODE
#define GL_TEXTURE_ENV_MODE 0x2200
#endif
#ifndef GL_TEXTURE_ENV_COLOR
#define GL_TEXTURE_ENV_COLOR 0x2201
#endif
#ifndef GL_MODULATE
#define GL_MODULATE 0x2100
#endif
#ifndef GL_DECAL
#define GL_DECAL 0x2101
#endif
#ifndef GL_ADD
#define GL_ADD 0x0104
#endif
#ifndef GL_COMBINE
#define GL_COMBINE 0x8570
#endif
#ifndef GL_COMBINE_RGB
#define GL_COMBINE_RGB 0x8571
#endif
#ifndef GL_COMBINE_ALPHA
#define GL_COMBINE_ALPHA 0x8572
#endif
#ifndef GL_RGB_SCALE
#define GL_RGB_SCALE 0x8573
#endif
#ifndef GL_ADD_SIGNED
#define GL_ADD_SIGNED 0x8574
#endif
#ifndef GL_INTERPOLATE
#define GL_INTERPOLATE 0x8575
#endif
#ifndef GL_CONSTANT
#define GL_CONSTANT 0x8576
#endif
#ifndef GL_PRIMARY_COLOR
#define GL_PRIMARY_COLOR 0x8577
#endif
#ifndef GL_PREVIOUS
#define GL_PREVIOUS 0x8578
#endif
#ifndef GL_SRC0_RGB
#define GL_SRC0_RGB 0x8580
#endif
#ifndef GL_SRC1_RGB
#define GL_SRC1_RGB 0x8581
#endif
#ifndef GL_SRC2_RGB
#define GL_SRC2_RGB 0x8582
#endif
#ifndef GL_SRC0_ALPHA
#define GL_SRC0_ALPHA 0x8588
#endif
#ifndef GL_SRC1_ALPHA
#define GL_SRC1_ALPHA 0x8589
#endif
#ifndef GL_SRC2_ALPHA
#define GL_SRC2_ALPHA 0x858A
#endif
#ifndef GL_OPERAND0_RGB
#define GL_OPERAND0_RGB 0x8590
#endif
#ifndef GL_OPERAND1_RGB
#define GL_OPERAND1_RGB 0x8591
#endif
#ifndef GL_OPERAND2_RGB
#define GL_OPERAND2_RGB 0x8592
#endif
#ifndef GL_OPERAND0_ALPHA
#define GL_OPERAND0_ALPHA 0x8598
#endif
#ifndef GL_OPERAND1_ALPHA
#define GL_OPERAND1_ALPHA 0x8599
#endif
#ifndef GL_OPERAND2_ALPHA
#define GL_OPERAND2_ALPHA 0x859A
#endif
#ifndef GL_ALPHA_SCALE
#define GL_ALPHA_SCALE 0x0D1C
#endif
#ifndef GL_SUBTRACT
#define GL_SUBTRACT 0x84E7
#endif
#ifndef GL_DOT3_RGB
#define GL_DOT3_RGB 0x86AE
#endif
#ifndef GL_DOT3_RGBA
#define GL_DOT3_RGBA 0x86AF
#endif
#ifndef GL_GENERATE_MIPMAP
#define GL_GENERATE_MIPMAP 0x8191
#endif
#ifndef GL_RESCALE_NORMAL
#define GL_RESCALE_NORMAL 0x803A
#endif
#ifndef GL_DITHER
#define GL_DITHER 0x0BD0
#endif
#ifndef GL_MULTISAMPLE
#define GL_MULTISAMPLE 0x809D
#endif
#ifndef GL_COLOR_LOGIC_OP
#define GL_COLOR_LOGIC_OP 0x0BF2
#endif
#ifndef GL_TEXTURE_FILTER_CONTROL
#define GL_TEXTURE_FILTER_CONTROL 0x8500
#endif
#ifndef GL_TEXTURE_LOD_BIAS
#define GL_TEXTURE_LOD_BIAS 0x8501
#endif
#ifndef GL_COORD_REPLACE_OES
#define GL_COORD_REPLACE_OES 0x8862
#endif
#ifndef GL_MAX_LIGHTS
#define GL_MAX_LIGHTS 0x0D31
#endif
#ifndef GL_MAX_VIEWPORT_DIMS
#define GL_MAX_VIEWPORT_DIMS 0x0D3A
#endif
#ifndef GL_MAX_TEXTURE_UNITS
#define GL_MAX_TEXTURE_UNITS 0x84E2
#endif
#ifndef GL_MAX_RENDERBUFFER_SIZE
#define GL_MAX_RENDERBUFFER_SIZE 0x84E8
#endif
#ifndef GL_COMPRESSED_TEXTURE_FORMATS
#define GL_COMPRESSED_TEXTURE_FORMATS 0x86A3
#endif
#define POINT_SPRITE_OES 0x8861
#define MATRIX_PALETTE_OES 0x8840
#define MAX_PALETTE_MATRICES_OES 0x8842
#define CURRENT_PALETTE_MATRIX_OES 0x8843
#define MATRIX_INDEX_ARRAY_OES 0x8844
#define MAX_VERTEX_UNITS_OES 0x86A4
#define WEIGHT_ARRAY_OES 0x86AD
#define POINT_SIZE_ARRAY_OES 0x8B9C
#define HINT_POINT_SMOOTH 0x0C51
#define HINT_LINE_SMOOTH 0x0C52
#define HINT_FOG 0x0C54
#define HINT_GENERATE_MIPMAP 0x8192

#define MAX_UNITS 2
#define MAX_LIGHTS 8
#define MAX_PALETTE 11           /* GL_MAX_PALETTE_MATRICES_OES of the iPhone's SGX */
#define MAX_VERTEX_UNITS 4       /* GL_MAX_VERTEX_UNITS_OES (the engine uses min(4, 11 / 3)) */
#define MAX_TEX 2048             /* GL_MAX_TEXTURE_SIZE, GL_MAX_RENDERBUFFER_SIZE */
#define MAX_VP 4096
#define MV_DEPTH 16              /* matrix stack depths (SGX) */
#define PROJ_DEPTH 4
#define TEX_DEPTH 4
#define TEX_NAMES 4096           /* VitaRender's VREN_MAX_TEXTURES */
#define OBJ_NAMES 65536          /* framebuffer / renderbuffer / buffer names we accept */
#define DRAWABLE_W 320           /* the game's drawable, before it has one (_GLSurfaceGetInfo) */
#define DRAWABLE_H 480
#define MAX_DRAW_INDICES 0xC000
#define UNKNOWN 0xffffffffu

/* ---- state ------------------------------------------------------------------ */

/* client arrays: vertex, normal, color and texture coordinates go to VitaRender;
 * the matrix palette's weights and matrix indices stay here */
enum { A_VERTEX, A_NORMAL, A_COLOR, A_TEX0, A_TEX1, A_WEIGHT, A_MATRIX, A_PSIZE, N_ARRAYS };
#define HOST_ARRAYS (A_TEX0 + MAX_UNITS)

typedef struct {
	int on;
	int size, stride;            /* stride as given (0: tightly packed) */
	uint32_t type;
	uintptr_t ptr;               /* client address, or offset into `buf` */
	uint32_t buf;                /* buffer bound to GL_ARRAY_BUFFER when it was given (0: client memory) */
} client_array;

/* A matrix stack, column-major like GL; m[d] is the top. */
typedef struct {
	float m[MV_DEPTH][16];
	int d, max;
	uint32_t mode;               /* GL_MODELVIEW, GL_PROJECTION or GL_TEXTURE */
	int unit;                    /* the texture unit of a GL_TEXTURE stack */
} mstack;

typedef struct {
	uint8_t made;                /* generated (or bound by name) and not deleted */
	uint8_t levels;              /* bit i: level i has an image */
	uint8_t rgb_rgba;            /* GL_RGB render target stored as RGBA, alpha held at 1 */
	uint8_t alpha_rgba;          /* GL_ALPHA expanded to RGBA (1,1,1,A) for ES2 shader */
	uint8_t gen_mip;             /* GL_GENERATE_MIPMAP (tracked only) */
	uint8_t compressed;          /* level 0 came from glCompressedTexImage2D */
	uint8_t ps2_rt;              /* 1024x512 PS2 scene render target, scaled to 544p (highres) */
	uint8_t edge_clamp;          /* flush-origin UI sprite (e.g. CREDIT.TM2): always GL_CLAMP_TO_EDGE */
	uint32_t base, type;         /* format and type of level 0 (compressed: internal format, type 0) */
	int w, h;
	uint32_t gen;                /* unique per level-0 image: framebuffers re-attach on a change */
	uint32_t min_f, mag_f, wrap_s, wrap_t;   /* the game's parameters */
	uint32_t h_min, h_mag, h_ws, h_wt;       /* what host GL has (0: unknown) */
} tex_info;

enum { ATT_NONE, ATT_RB, ATT_TEX };
typedef struct {
	int kind;
	uint32_t name;
} attachment;

typedef struct {
	uint8_t made;
	attachment color, depth, stencil;
	uint32_t host;               /* VitaRender framebuffer (made when first drawn to), 0 = none */
	uint32_t host_tex, host_gen; /* the texture image attached to it */
	uint32_t host_depth;         /* VitaRender depth/stencil renderbuffer when depth is attached */
	int host_dw, host_dh;
} fbo_info;

typedef struct {
	uint8_t made, storage;
	int w, h;
	uint32_t fmt;                /* internal format */
} rbo_info;

typedef struct {
	uint8_t made;
	uint32_t host;               /* VitaRender buffer */
	uint8_t *data;               /* CPU copy of the contents */
	uint32_t size, usage;
} buf_info;

static struct {
	uint32_t err;
	/* capabilities drawn by VitaRender or emulated here */
	int blend, cull, depth_test, alpha_test, lighting, fog, color_material, normalize, rescale, poly_fill;
	int scissor, palette;
	uint8_t light_on[MAX_LIGHTS];
	uint8_t caps[32];            /* the other capabilities, by index in TRACKED_CAPS */
	uint32_t blend_src, blend_dst;
	uint32_t alpha_func;
	float alpha_ref;
	uint32_t depth_func;
	int depth_mask;
	uint32_t cull_mode, front_face, shade_model;
	float poly_factor, poly_units;
	uint8_t cmask[4];
	int scissor_box[4], scissor_set;
	float color[4];
	int two_side;
	float spot_dir[MAX_LIGHTS][3], spot_exp[MAX_LIGHTS], spot_cutoff[MAX_LIGHTS];   /* tracked */
	uint32_t hint[5];            /* perspective, point, line, fog, mipmap */
	int unpack_align, pack_align;
	int active, client_active;
	struct {
		uint32_t tex;
		int on;
		uint32_t env_mode;
		float lod_bias;          /* GL_TEXTURE_FILTER_CONTROL (tracked) */
	} unit[MAX_UNITS];
	client_array arr[N_ARRAYS];
	uint32_t array_buffer, element_buffer;
	uint32_t mode;
	mstack mv, proj, tex[MAX_UNITS];
	float pal[MAX_PALETTE][16];
	int cur_pal;
	uint32_t pal_gen;            /* changes with any palette matrix */
	float clear[4];
	float clear_depth;           /* glClearDepthf */
	int vp[4], vp_set;
	uint32_t fb, rb;
	struct {
		uint32_t rb;             /* 0: none yet */
		int w, h;
		uint32_t fmt;
	} drawable;
	struct {
		uint32_t tex, fb, depth_rbo; /* VitaRender texture, framebuffer and depth RBO of the screen image */
		int w, h;
		float scale;             /* screen pixels per drawable pixel */
	} screen;
	uint32_t frames;
} G;

/* What VitaRender has, for the state sent lazily. */
static struct {
	uint32_t fb;                 /* bound framebuffer, UNKNOWN */
	int vp[4], vp_ok;
	float adjust[16];            /* scissor remap premultiplied into the projection */
	int adjust_on;               /* 1 applied, 0 not, -1 unknown */
	int mask;                    /* color mask bits r g b a, -1 unknown */
	int depth_on;                /* GL_DEPTH_TEST, -1 unknown */
	int unit, cunit;             /* active texture unit, -1 unknown */
	uint32_t bound[MAX_UNITS];   /* texture bound per unit, UNKNOWN */
	int tex_on[MAX_UNITS];       /* unit texturing active for shaders, -1 unknown */
	uint32_t mode;               /* unused in ES2 (kept for struct compat) */
	uint32_t abuf, ebuf;         /* VitaRender buffers bound to GL_ARRAY_BUFFER / GL_ELEMENT_ARRAY_BUFFER */
	unsigned attr_mask;          /* enabled vertex attrib array bitmask (bits 0..3) */
	uint32_t mvp_gen, tex_gen;   /* matrix generations for uniform caching */
	uint32_t ffp_mvp_gen, ffp_tex_gen;
	uint32_t cached_mvp_gen;
	float cached_mvp[16];
	int lazy_ptrs;
	unsigned ptr_dirty;
} H;

static tex_info *texs;
static uint32_t ntexs;
static fbo_info *fbos;
static uint32_t nfbos;
static rbo_info *rbos;
static uint32_t nrbos;
static buf_info *bufs;
static uint32_t nbufs;
static uint32_t tex_gen;
/* wrap hints from services/mvc2_gs.c: bit 0 valid, bit 1 clamp S, bit 2 clamp T */
static uint8_t wrap_hint[TEX_NAMES];

#define PS2_RT_W 1536   /* 1024x512 PS2 FBO -> 640x448 corner at 960x546 (native Vita 544p) */
#define PS2_RT_H 624
#define WIDE_PAD 103.1405f   /* (640 * 960 / 726 - 640) / 2: aligns 0..640 with 4:3 117..843 */

int svc_switch_file(const char *name);
const char *svc_option_text(const char *name);
int svc_option_int(const char *name, int def);
int svc_conf_set(const char *const *keys, const char *const *values, int n) __attribute__((weak));
int mvc2_in_match(void) __attribute__((weak));
int mvc2_stage_id(void) __attribute__((weak));

static int gfx_loaded;
static int gfx_aspect;    /* GLES_ASPECT_* */
static int gfx_highres;   /* conf.ini highres=1 (default): 544p FBO + 1:1 screen */
static int gfx_sharp;     /* conf.ini filter=sharp: GL_NEAREST presentation */
static int gfx_borders;   /* conf.ini borders=marble (default) vs off */
static int gfx_widebg;    /* !nowidebg: widen full-screen fades/sky in WIDE */
static int frame_wide;    /* 1 while the current frame renders WIDE (in a match) */

static void gfx_reset_defaults(void *user)
{
	(void)user;
	gfx_aspect  = GLES_ASPECT_WIDE;
	gfx_highres = 1;
	gfx_sharp   = 0;
	gfx_borders = 1;
	if (svc_conf_set) {
		static const char *const keys[4] = { "screen", "highres", "filter", "borders" };
		static const char *const vals[4] = { "wide", "1", "smooth", "marble" };
		svc_conf_set(keys, vals, 4);
	}
	if (G.screen.tex) {
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, G.screen.tex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		H.bound[0] = UNKNOWN;
		H.unit = -1;
	}
	tlog("gles: graphics options reset to defaults (wide, highres=1, smooth, borders=marble)");
}

static void gfx_options_load(void)
{
	if (gfx_loaded)
		return;
	gfx_loaded = 1;
	const char *s = svc_option_text("screen");
	if (s) {
		if (!strcasecmp(s, "stretched") || !strcasecmp(s, "stretch"))
			gfx_aspect = GLES_ASPECT_STRETCHED;
		else if (!strcasecmp(s, "original") || !strcasecmp(s, "4:3"))
			gfx_aspect = GLES_ASPECT_ORIGINAL;
		else
			gfx_aspect = GLES_ASPECT_WIDE;
	} else {
		gfx_aspect = svc_switch_file("widescreen") ? GLES_ASPECT_WIDE : GLES_ASPECT_ORIGINAL;
	}
	gfx_highres = svc_option_int("highres", 1) != 0;
	const char *f = svc_option_text("filter");
	gfx_sharp = f && !strcasecmp(f, "sharp");
	const char *b = svc_option_text("borders");
	gfx_borders = !(b && (!strcasecmp(b, "off") || !strcasecmp(b, "0") || !strcasecmp(b, "none") ||
	                      !strcasecmp(b, "false") || !strcasecmp(b, "no")));
	gfx_widebg = !svc_switch_file("nowidebg");
	vrenAddResetDefaultsCallback(gfx_reset_defaults, NULL);
	static const char *const aname[3] = { "wide", "stretched", "original" };
	tlog("gles: screen=%s highres=%d filter=%s borders=%s", aname[gfx_aspect], gfx_highres,
	     gfx_sharp ? "sharp" : "smooth", gfx_borders ? "on" : "off");
}

int gles_aspect_mode(void)
{
	gfx_options_load();
	return gfx_aspect;
}

int gles_wide_active(void)
{
	gfx_options_load();
	return gfx_aspect == GLES_ASPECT_WIDE && mvc2_in_match && mvc2_in_match();
}

void gles_tex_wrap_hint(uint32_t tex_name, int clamp_s, int clamp_t)
{
	if (tex_name > 0 && tex_name < TEX_NAMES)
		wrap_hint[tex_name] = (uint8_t)(1u | (clamp_s ? 2u : 0u) | (clamp_t ? 4u : 0u));
}

static const float IDENTITY[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

/* Capabilities that are tracked only: valid on iOS, nothing to draw here
 * (no stencil buffer; dithering and multisampling do not apply). */
static const uint16_t TRACKED_CAPS[] = {
	GL_DITHER, GL_MULTISAMPLE, 0x0b20 /* LINE_SMOOTH */, 0x0b10 /* POINT_SMOOTH */, 0x0bf2 /* COLOR_LOGIC_OP */,
	0x3000, 0x3001, 0x3002, 0x3003, 0x3004, 0x3005 /* CLIP_PLANEi */, 0x809e, 0x809f, 0x80a0 /* SAMPLE_* */,
	POINT_SPRITE_OES, 0x0b90 /* STENCIL_TEST */,
};
#define N_TRACKED ((int)(sizeof(TRACKED_CAPS) / sizeof(TRACKED_CAPS[0])))

/* Enabling these would change the image in ways this module does not emulate. */
static const char *unemulated(uint32_t cap)
{
	switch (cap) {
	case 0x0bf2: return "GL_COLOR_LOGIC_OP";
	case 0x8861: return "GL_POINT_SPRITE_OES";
	case 0x0b90: return "GL_STENCIL_TEST";
	case 0x3000: case 0x3001: case 0x3002: case 0x3003: case 0x3004: case 0x3005: return "GL_CLIP_PLANEi";
	default: return NULL;
	}
}

/* ---- helpers ---------------------------------------------------------------- */

static void set_error(uint32_t e)
{
	if (!G.err)
		G.err = e;
}

/* One log line per key (a kind in the top byte, a value below). */
enum { W_CAP = 1, W_GETINT, W_TEXFMT, W_DRAWABLE, W_FBO, W_ARRAY, W_UNIT, W_MIPMAP, W_DRAW, W_NAME, W_FEATURE,
	W_RGB_TARGET, W_UPLOAD, W_BUFFER, W_SKIN, W_SCREEN };
static void warn_once(uint32_t key, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void warn_once(uint32_t key, const char *fmt, ...)
{
	static uint32_t seen[128];
	static int nseen;
	for (int i = 0; i < nseen; i++)
		if (seen[i] == key)
			return;
	if (nseen < 128)
		seen[nseen++] = key;
	char msg[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	tlog("gles: %s", msg);
}
#define WKEY(kind, v) (((uint32_t)(kind) << 24) | ((uint32_t)(v) & 0xffffff))

/* guest arrays may be unaligned */
static inline uint32_t rd32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void wr32(void *p, uint32_t v) { memcpy(p, &v, 4); }
static inline float rdf(const void *p, int i) { float v; memcpy(&v, (const char *)p + 4 * i, 4); return v; }

/* Grow a table of `elem`-byte rows so that row `name` exists (zeroed). */
static int grow(void **tab, uint32_t *n, size_t elem, uint32_t name, uint32_t limit)
{
	if (name < *n)
		return 1;
	if (name >= limit)
		return 0;
	uint32_t m = *n ? *n : 64;
	while (m <= name)
		m *= 2;
	if (m > limit)
		m = limit;
	void *t = realloc(*tab, (size_t)m * elem);
	if (!t)
		return 0;
	memset((char *)t + (size_t)*n * elem, 0, (size_t)(m - *n) * elem);
	*tab = t;
	*n = m;
	return 1;
}

static float clamp01(float x) { return x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f; }   /* NaN -> 0 */

/* An enum the HAL passes as a float (glTexEnvf, glTexParameterf, glFogf);
 * 0 (invalid everywhere it is used) for NaN or values no enum has. */
static uint32_t f2enum(float f) { return f >= 0.0f && f < 1048576.0f ? (uint32_t)f : 0; }

static tex_info *tex_get(uint32_t name) { return name < ntexs && texs[name].made ? &texs[name] : NULL; }

/* The record of a texture name, made when first seen (binding an unused name
 * creates it in GL). `host_defaults`: VitaRender just reset its parameters. */
static tex_info *tex_make(uint32_t name, int host_defaults)
{
	if (!grow((void **)&texs, &ntexs, sizeof(tex_info), name, TEX_NAMES)) {
		warn_once(WKEY(W_NAME, 1), "texture name %u over limit %d", (unsigned)name, TEX_NAMES);
		return NULL;
	}
	tex_info *t = &texs[name];
	if (!t->made) {
		memset(t, 0, sizeof(*t));
		t->made = 1;
		t->min_f = GL_NEAREST_MIPMAP_LINEAR;
		t->mag_f = GL_LINEAR;
		t->wrap_s = t->wrap_t = GL_REPEAT;
		if (host_defaults) {          /* VitaRender's glGenTextures defaults */
			t->h_min = t->h_mag = GL_LINEAR;
			t->h_ws = t->h_wt = GL_REPEAT;
		}
	}
	return t;
}

static int tex_complete(const tex_info *t) { return t && (t->levels & 1) && t->w > 0 && t->h > 0; }

static fbo_info *fbo_get(uint32_t name) { return name && name < nfbos && fbos[name].made ? &fbos[name] : NULL; }
static rbo_info *rbo_get(uint32_t name) { return name && name < nrbos && rbos[name].made ? &rbos[name] : NULL; }
static buf_info *buf_get(uint32_t name) { return name && name < nbufs && bufs[name].made ? &bufs[name] : NULL; }

static fbo_info *fbo_make(uint32_t name)
{
	if (!grow((void **)&fbos, &nfbos, sizeof(fbo_info), name, OBJ_NAMES))
		return NULL;
	fbos[name].made = 1;
	return &fbos[name];
}

static rbo_info *rbo_make(uint32_t name)
{
	if (!grow((void **)&rbos, &nrbos, sizeof(rbo_info), name, OBJ_NAMES))
		return NULL;
	rbo_info *r = &rbos[name];
	if (!r->made) {
		memset(r, 0, sizeof(*r));
		r->made = 1;
		r->fmt = GL_RGBA4;           /* GL_RENDERBUFFER_INTERNAL_FORMAT without storage */
	}
	return r;
}

/* A buffer object, with its VitaRender buffer, made when first generated or bound. */
static buf_info *buf_make(uint32_t name)
{
	if (!grow((void **)&bufs, &nbufs, sizeof(buf_info), name, OBJ_NAMES))
		return NULL;
	buf_info *b = &bufs[name];
	if (!b->made) {
		memset(b, 0, sizeof(*b));
		GLuint h = 0;
		glGenBuffers(1, &h);
		if (!h)
			return NULL;
		b->made = 1;
		b->host = h;
		b->usage = GL_STATIC_DRAW;
	}
	return b;
}

/* Bytes per texel of a valid ES 1.1 (format, type) pair, 0 when invalid. */
static int texel_bytes(uint32_t fmt, uint32_t type)
{
	switch (type) {
	case GL_UNSIGNED_BYTE:
		return fmt == GL_RGBA ? 4 : fmt == GL_RGB ? 3 : fmt == GL_LUMINANCE_ALPHA ? 2
		     : (fmt == GL_ALPHA || fmt == GL_LUMINANCE) ? 1 : 0;
	case GL_UNSIGNED_SHORT_5_6_5: return fmt == GL_RGB ? 2 : 0;
	case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1: return fmt == GL_RGBA ? 2 : 0;
	default: return 0;
	}
}

static int format_ok(uint32_t fmt)
{
	return fmt == GL_ALPHA || fmt == GL_RGB || fmt == GL_RGBA || fmt == GL_LUMINANCE || fmt == GL_LUMINANCE_ALPHA;
}

static int type_ok(uint32_t type)
{
	return type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4
	    || type == GL_UNSIGNED_SHORT_5_5_5_1;
}

/* Render target format of a texture image; 0 when not color-renderable. */
static uint32_t target_format(const tex_info *t)
{
	if (t->compressed)
		return 0;
	if (t->type == GL_UNSIGNED_SHORT_5_6_5) return GL_RGB565;
	if (t->type == GL_UNSIGNED_SHORT_4_4_4_4) return GL_RGBA4;
	if (t->type == GL_UNSIGNED_SHORT_5_5_5_1) return GL_RGB5_A1;
	return t->base == GL_RGB ? GL_RGB8 : t->base == GL_RGBA ? GL_RGBA8 : 0;
}

static int depth_format(uint32_t fmt) { return fmt == GL_DEPTH_COMPONENT16 || fmt == 0x81A6 || fmt == GL_DEPTH24_STENCIL8; }
static int stencil_format(uint32_t fmt) { return fmt == 0x8D48 || fmt == GL_DEPTH24_STENCIL8; }

/* Color channel sizes of a render target format (0 for depth and stencil). */
static void format_bits(uint32_t fmt, int b[4])
{
	static const int bits[][4] = { { 5, 6, 5, 0 }, { 4, 4, 4, 4 }, { 5, 5, 5, 1 }, { 8, 8, 8, 0 }, { 8, 8, 8, 8 }, { 0, 0, 0, 0 } };
	int i = fmt == GL_RGB565 ? 0 : fmt == GL_RGBA4 ? 1 : fmt == GL_RGB5_A1 ? 2 : fmt == GL_RGB8 ? 3 : fmt == GL_RGBA8 ? 4 : 5;
	memcpy(b, bits[i], sizeof(bits[i]));
}

static int type_bytes(uint32_t type)
{
	switch (type) {
	case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
	case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
	default: return 4;               /* GL_FLOAT, GL_FIXED */
	}
}

static int array_stride(const client_array *a) { return a->stride ? a->stride : a->size * type_bytes(a->type); }

/* ---- matrices ----------------------------------------------------------------- */

static void mat_identity(float *m) { memcpy(m, IDENTITY, sizeof(IDENTITY)); }

/* out = a * b (column-major); out may be a or b */
static void mat_mul(float *out, const float *a, const float *b)
{
	float r[16];
	for (int c = 0; c < 4; c++)
		for (int row = 0; row < 4; row++)
			r[c * 4 + row] = a[row] * b[c * 4] + a[4 + row] * b[c * 4 + 1] + a[8 + row] * b[c * 4 + 2] + a[12 + row] * b[c * 4 + 3];
	memcpy(out, r, sizeof(r));
}

static void stack_init(mstack *s, int max, uint32_t mode, int unit)
{
	s->d = 0;
	s->max = max;
	s->mode = mode;
	s->unit = unit;
	mat_identity(s->m[0]);
}

static mstack *cur_stack(void)
{
	return G.mode == GL_PROJECTION ? &G.proj : G.mode == GL_TEXTURE ? &G.tex[G.active] : &G.mv;
}

static void host_unit(int u)
{
	if (H.unit != u) {
		glActiveTexture(GL_TEXTURE0 + u);
		H.unit = u;
	}
}

/* Matrix stacks are tracked in G and uploaded to uMVP / uTexMat lazily at draw time. */
static void host_load(const mstack *s)
{
	if (s->mode == GL_TEXTURE) {
		if (s->unit == 0)
			H.tex_gen++;
	} else {
		H.mvp_gen++;
	}
}

/* ---- host state ----------------------------------------------------------------- */

static void host_bind(int u, uint32_t name)
{
	host_unit(u);
	if (H.bound[u] != name) {
		glBindTexture(GL_TEXTURE_2D, name);
		H.bound[u] = name;
	}
}

/* Make `name` the texture host texture calls act on (the game's active unit). */
static void host_select(uint32_t name) { host_bind(G.active, name); }

static void host_fb(uint32_t fb)
{
	if (H.fb != fb) {
		glBindFramebuffer(GL_FRAMEBUFFER, fb);
		H.fb = fb;
	}
}

static void host_abuf(uint32_t host)
{
	if (H.abuf != host) {
		glBindBuffer(GL_ARRAY_BUFFER, host);
		H.abuf = host;
	}
}

static void host_ebuf(uint32_t host)
{
	if (H.ebuf != host) {
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, host);
		H.ebuf = host;
	}
}

static void host_cap(uint32_t cap, int on)
{
	if (on)
		glEnable(cap);
	else
		glDisable(cap);
}

static uint32_t base_filter(uint32_t f)
{
	if (f >= GL_NEAREST_MIPMAP_NEAREST && f <= GL_LINEAR_MIPMAP_LINEAR)
		return (f & 1) ? GL_LINEAR : GL_NEAREST;
	return f;
}

/* The game's texture parameters to VitaRender (t is bound on the host's active unit). */
static void apply_params(tex_info *t)
{
	uint32_t name = (uint32_t)(t - texs);
	uint32_t min = base_filter(t->min_f), mag = t->mag_f;
	uint32_t ws = t->wrap_s, wt = t->wrap_t;
	if (t->ps2_rt) {
		gfx_options_load();
		min = mag = gfx_sharp ? GL_NEAREST : GL_LINEAR;
		ws = wt = GL_CLAMP_TO_EDGE;
	} else if (t->edge_clamp || (min == GL_NEAREST && mag == GL_NEAREST)) {
		/* Flush-edge UI textures and 2D fighter/effect sprites (always GL_NEAREST)
		 * must clamp from frame 1 so 544p fractional scaling never wraps opposite
		 * border rows/columns onto the top or left edge of a sprite. */
		ws = wt = GL_CLAMP_TO_EDGE;
	} else if (name < TEX_NAMES && (wrap_hint[name] & 1)) {
		ws = (wrap_hint[name] & 2) ? GL_CLAMP_TO_EDGE : GL_REPEAT;
		wt = (wrap_hint[name] & 4) ? GL_CLAMP_TO_EDGE : GL_REPEAT;
	}
	if (t->h_min != min) {
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
		t->h_min = min;
	}
	if (t->h_mag != mag) {
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
		t->h_mag = mag;
	}
	if (t->h_ws != ws) {
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, ws);
		t->h_ws = ws;
	}
	if (t->h_wt != wt) {
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wt);
		t->h_wt = wt;
	}
}

/* Array types VitaRender reads natively. */
static int host_type_ok(int kind, uint32_t type)
{
	switch (kind) {
	case A_VERTEX: return type == GL_FLOAT || type == GL_SHORT || type == GL_BYTE;
	case A_NORMAL: return type == GL_FLOAT || type == GL_SHORT || type == GL_BYTE;
	case A_COLOR: return type == GL_UNSIGNED_BYTE || type == GL_FLOAT;
	default: return type == GL_FLOAT || type == GL_SHORT || type == GL_BYTE;
	}
}

static const char *array_name(int kind)
{
	static const char *const names[N_ARRAYS] = { "vertex", "normal", "color", "texcoord 0", "texcoord 1", "weight",
		"matrix index", "point size" };
	return names[kind];
}

/* Bind client/VBO array `kind` to ES2 attribute `slot`, offset by `skip` vertices. */
static void host_attrib_at(int kind, GLuint slot, int skip)
{
	client_array *a = &G.arr[kind];
	if (!host_type_ok(kind, a->type)) {
		warn_once(WKEY(W_ARRAY, kind << 16 | a->type), "%s array type 0x%x unsupported", array_name(kind),
		          (unsigned)a->type);
		return;
	}
	buf_info *b = a->buf ? buf_get(a->buf) : NULL;
	host_abuf(b ? b->host : 0);
	const void *p = (const void *)(a->ptr + (uintptr_t)skip * array_stride(a));
	GLboolean norm = (kind == A_COLOR && a->type == GL_UNSIGNED_BYTE) ? GL_TRUE : GL_FALSE;
	glVertexAttribPointer(slot, a->size, a->type, norm, a->stride, p);
}

static void host_pointer(int kind) { H.ptr_dirty &= ~(1u << kind); }
static void sync_pointers(void) { H.ptr_dirty = 0; }
static void host_client(int kind) { (void)kind; }

/* ---- VitaRender FFP (vren_ffp) shader binding for OpenGL ES 1.1 draws ----------- */

/* Compute MVP (with optional scissor adjustment and optional identity MV for skinned draws). */
static void es1_compute_mvp(float mvp[16], int identity_mv)
{
	const float *proj = G.proj.m[G.proj.d];
	float proj_adj[16];
	if (H.adjust_on == 1) {
		mat_mul(proj_adj, H.adjust, proj);
		proj = proj_adj;
	}
	if (identity_mv)
		memcpy(mvp, proj, 64);
	else
		mat_mul(mvp, proj, G.mv.m[G.mv.d]);
}

static int last_draw_fog;
static float last_draw_fog_col[4];

/* Bind the matching VitaRender FFP shader and upload uniforms lazily for an ES1 draw.
 * Returns 0 if the draw is culled (GL_NEVER) or shader unavailable. */
static int es1_bind_draw(int col_on, int tex_on, int fog_on, const float fog_col[4], int identity_mv)
{
	if (fog_on && fog_col) {
		last_draw_fog = 1;
		memcpy(last_draw_fog_col, fog_col, 16);
	} else {
		last_draw_fog = 0;
	}
	int has_tex = fog_on ? 1 : (tex_on && H.tex_on[0] == 1);
	GLenum env0 = (!fog_on && has_tex) ? G.unit[0].env_mode : GL_MODULATE;
	int replace_col = has_tex && !fog_on && env0 == GL_REPLACE;
	int has_col = fog_on ? 1 : (col_on && !replace_col);
	if (G.alpha_test && G.alpha_func == GL_NEVER)
		return 0;

	if (identity_mv) {
		float mvp[16];
		es1_compute_mvp(mvp, 1);
		vrenFfpSetMvpMatrix(mvp);
		H.ffp_mvp_gen = 0;
	} else if (H.ffp_mvp_gen != H.mvp_gen) {
		if (H.cached_mvp_gen != H.mvp_gen) {
			es1_compute_mvp(H.cached_mvp, 0);
			H.cached_mvp_gen = H.mvp_gen;
		}
		vrenFfpSetMvpMatrix(H.cached_mvp);
		H.ffp_mvp_gen = H.mvp_gen;
	}
	if (fog_on) {
		if (H.ffp_tex_gen != 0) {
			vrenFfpSetTexMatrix0(NULL);
			H.ffp_tex_gen = 0;
		}
	} else if (has_tex && H.ffp_tex_gen != H.tex_gen) {
		vrenFfpSetTexMatrix0(G.tex[0].m[G.tex[0].d]);
		H.ffp_tex_gen = H.tex_gen;
	}
	if (has_tex)
		vrenFfpTexEnvMode(0, env0);
	if (!has_col) {
		if (replace_col)
			vrenFfpColor4f(1.0f, 1.0f, 1.0f, 1.0f);
		else
			vrenFfpColor4f(G.color[0], G.color[1], G.color[2], G.color[3]);
	}
	int use_atest = G.alpha_test && G.alpha_func != GL_ALWAYS;
	vrenFfpSetAlphaTest(use_atest != 0);
	if (use_atest)
		vrenFfpAlphaFunc(G.alpha_func, G.alpha_ref);

	if (!vrenFfpPrepareBind(has_col != 0, has_tex != 0, false, fog_on != 0, fog_on ? fog_col : NULL))
		return 0;
	H.attr_mask = 1u | (has_col ? 2u : 0u) | (has_tex ? 4u : 0u) | (fog_on ? 8u : 0u);
	return 1;
}

/* Bind ES1 client/VBO arrays for an unbatched draw starting at vertex `skip`. */
static int es1_bind_arrays(int skip, int identity_mv, const void *override_pos)
{
	int col_on = G.arr[A_COLOR].on;
	int tex_on = G.arr[A_TEX0].on;
	if (!es1_bind_draw(col_on, tex_on, 0, NULL, identity_mv))
		return 0;
	if (override_pos) {
		host_abuf(0);
		glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 16, override_pos);
	} else {
		host_attrib_at(A_VERTEX, 0, skip);
	}
	if (H.attr_mask & 2u)
		host_attrib_at(A_COLOR, 1, skip);
	if (H.attr_mask & 4u)
		host_attrib_at(A_TEX0, 2, skip);
	return 1;
}

/* The ES2-supported capabilities and state. */
static void host_send_caps(void)
{
	host_cap(GL_BLEND, G.blend);
	host_cap(GL_CULL_FACE, G.cull);
	host_cap(GL_POLYGON_OFFSET_FILL, G.poly_fill);
}

static void host_send_state(void)
{
	glBlendFunc(G.blend_src, G.blend_dst);
	glDepthFunc(G.depth_func);
	glDepthMask(G.depth_mask ? GL_TRUE : GL_FALSE);
	glCullFace(G.cull_mode);
	glFrontFace(G.front_face);
	glPolygonOffset(G.poly_factor, G.poly_units);
}

/* Send the whole state again: at context creation and after our own or
 * foreign drawing. */
static void host_resync(void)
{
	H.fb = UNKNOWN;
	H.vp_ok = 0;
	H.adjust_on = -1;
	H.mask = -1;
	H.depth_on = -1;
	H.unit = H.cunit = -1;
	H.mode = 0;
	H.abuf = H.ebuf = UNKNOWN;
	for (unsigned i = 0; i < 4; i++)
		glDisableVertexAttribArray(i);
	H.attr_mask = 0;
	glUseProgram(0);
	vrenFfpInvalidateState();
	H.mvp_gen++;
	H.tex_gen++;
	if (!H.mvp_gen)
		H.mvp_gen = 1;
	if (!H.tex_gen)
		H.tex_gen = 1;
	H.ffp_mvp_gen = 0;
	H.ffp_tex_gen = 0;
	for (int u = 0; u < MAX_UNITS; u++) {
		H.bound[u] = UNKNOWN;
		H.tex_on[u] = -1;
	}
	glDisable(GL_STENCIL_TEST);
	glDisable(GL_SCISSOR_TEST);      /* emulated via viewport + projection adjust */
	host_send_caps();
	host_send_state();
	buf_info *eb = buf_get(G.element_buffer);
	host_ebuf(eb ? eb->host : 0);
}

/* A plain state for our own drawing on the display (the present and the
 * alert overlay). host_resync undoes it. */
static void host_neutral(void)
{
	static const uint32_t off[] = { GL_BLEND, GL_CULL_FACE, GL_POLYGON_OFFSET_FILL,
		GL_DEPTH_TEST, GL_STENCIL_TEST, GL_SCISSOR_TEST };
	for (unsigned i = 0; i < sizeof(off) / sizeof(off[0]); i++)
		glDisable(off[i]);
	H.depth_on = 0;
	for (int u = 0; u < MAX_UNITS; u++)
		H.tex_on[u] = 0;
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	H.mask = 15;
	for (unsigned i = 0; i < 4; i++)
		glDisableVertexAttribArray(i);
	H.attr_mask = 0;
	glUseProgram(0);
	vrenFfpInvalidateState();
	host_abuf(0);
	host_ebuf(0);
}

/* ---- targets ---------------------------------------------------------------- */

enum { T_SCREEN = 1, T_TEXTURE };

typedef struct {
	int kind;
	uint32_t host;               /* VitaRender framebuffer */
	int w, h;                    /* size in the game's pixels */
	float sx, sy;                /* VitaRender pixels per game pixel */
	int hold;                    /* alpha held at 1 */
	int depth;                   /* has a depth buffer for the game */
} target;

static int present_geometry(float r[4], int *dw, int *dh);

static int fbo_has_depth(const fbo_info *f)
{
	if (!f || f->depth.kind != ATT_RB)
		return 0;
	rbo_info *r = rbo_get(f->depth.name);
	return r && r->storage && depth_format(r->fmt);
}

/* The VitaRender framebuffer of a texture target, attached to its current image
 * and an S8D24 depth renderbuffer whenever depth is attached. */
static uint32_t host_target(fbo_info *f, tex_info *t)
{
	if (!f->host) {
		GLuint n = 0;
		glGenFramebuffers(1, &n);
		if (!n) {
			warn_once(WKEY(W_FBO, 1), "render target: out of VitaRender framebuffers");
			return 0;
		}
		f->host = n;
		f->host_tex = f->host_gen = 0;
	}
	if (f->host_tex != f->color.name || f->host_gen != t->gen) {
		host_fb(f->host);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, f->color.name, 0);
		f->host_tex = f->color.name;
		f->host_gen = t->gen;
		if (t->base == GL_RGB && t->type == GL_UNSIGNED_BYTE && !t->rgb_rgba)
			warn_once(WKEY(W_RGB_TARGET, 0), "RGB texture with pixels as target: 24-bit surface");
	}
	if (fbo_has_depth(f)) {
		int hw = (t->ps2_rt && gfx_highres) ? PS2_RT_W : t->w;
		int hh = (t->ps2_rt && gfx_highres) ? PS2_RT_H : t->h;
		if (!f->host_depth || f->host_dw != hw || f->host_dh != hh) {
			if (!f->host_depth) {
				GLuint dr = 0;
				glGenRenderbuffers(1, &dr);
				f->host_depth = dr;
			}
			if (f->host_depth) {
				glBindRenderbuffer(GL_RENDERBUFFER, f->host_depth);
				glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, hw, hh);
				host_fb(f->host);
				glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT,
				                          GL_RENDERBUFFER, f->host_depth);
				f->host_dw = hw;
				f->host_dh = hh;
			}
		}
	}
	return f->host;
}

/* What the bound framebuffer draws to; 0 when nothing. */
static int target_get(target *t)
{
	fbo_info *f = fbo_get(G.fb);
	if (G.fb == 0 || (f && f->color.kind == ATT_RB && G.drawable.rb && f->color.name == G.drawable.rb)) {
		if (!G.screen.fb)
			return 0;
		if (G.fb == 0)
			warn_once(WKEY(W_FBO, 2), "framebuffer 0 bound: drawn to screen");
		t->kind = T_SCREEN;
		t->host = G.screen.fb;
		t->w = G.drawable.w;
		t->h = G.drawable.h;
		float r[4];
		int rot = present_geometry(r, NULL, NULL);
		if (rot) {
			t->sx = r[3] / (float)G.drawable.w;
			t->sy = r[2] / (float)G.drawable.h;
		} else {
			t->sx = r[2] / (float)G.drawable.w;
			t->sy = r[3] / (float)G.drawable.h;
		}
		t->hold = G.drawable.fmt != GL_RGBA8;    /* RGB565 */
		t->depth = G.fb == 0 || fbo_has_depth(f);
		return 1;
	}
	if (!f || f->color.kind != ATT_TEX)
		return 0;
	tex_info *x = tex_get(f->color.name);
	if (!tex_complete(x) || !target_format(x)) {
		static int told;
		if (!told++)
			tlog("gles: framebuffer %u: texture %u not a target, complete %d format %d", (unsigned)G.fb,
			     (unsigned)f->color.name, tex_complete(x), target_format(x));
		return 0;
	}
	uint32_t host = host_target(f, x);
	if (!host)
		return 0;
	t->kind = T_TEXTURE;
	t->host = host;
	t->w = x->w;
	t->h = x->h;
	t->sx = (x->ps2_rt && gfx_highres) ? (float)PS2_RT_W / (float)x->w : 1.0f;
	t->sy = (x->ps2_rt && gfx_highres) ? (float)PS2_RT_H / (float)x->h : 1.0f;
	t->hold = x->rgb_rgba;
	t->depth = fbo_has_depth(f);
	return 1;
}

static int scale_coord(int v, float s) { return (int)floorf((float)v * s + 0.5f); }

/* A rectangle of game pixels in VitaRender pixels. */
static void scale_rect(const int r[4], float sx, float sy, int out[4])
{
	int x0 = scale_coord(r[0], sx), x1 = scale_coord(r[0] + r[2], sx);
	int y0 = scale_coord(r[1], sy), y1 = scale_coord(r[1] + r[3], sy);
	out[0] = x0;
	out[1] = y0;
	out[2] = x1 - x0;
	out[3] = y1 - y0;
}

/* r = r intersected with c; 0 when empty */
static int clip_rect(int r[4], const int c[4])
{
	int x0 = r[0] > c[0] ? r[0] : c[0], y0 = r[1] > c[1] ? r[1] : c[1];
	int x1 = r[0] + r[2] < c[0] + c[2] ? r[0] + r[2] : c[0] + c[2];
	int y1 = r[1] + r[3] < c[1] + c[3] ? r[1] + r[3] : c[1] + c[3];
	if (x1 <= x0 || y1 <= y0)
		return 0;
	r[0] = x0;
	r[1] = y0;
	r[2] = x1 - x0;
	r[3] = y1 - y0;
	return 1;
}

/*
 * The VitaRender viewport for a draw on t and the scissor emulation: with the
 * scissor test on and a box smaller than the viewport, the draw goes to the
 * box (clipped to the viewport) and clip space is remapped from the viewport
 * onto it, x' = x * vw / bw + w * (2 (vx - bx) + vw - bw) / bw (y alike), so
 * every primitive lands where the game's viewport puts it and is clipped at
 * the box. Returns 0 when nothing can be drawn.
 */
static int draw_viewport(const target *t, int hv[4], float adj[16], int *adj_on)
{
	scale_rect(G.vp, t->sx, t->sy, hv);
	*adj_on = 0;
	if (hv[2] <= 0 || hv[3] <= 0)
		return 0;
	if (!G.scissor)
		return 1;
	int b[4];
	scale_rect(G.scissor_box, t->sx, t->sy, b);
	if (!clip_rect(b, hv))
		return 0;
	if (!memcmp(b, hv, sizeof(b)))
		return 1;
	float bw = (float)b[2], bh = (float)b[3];
	mat_identity(adj);
	adj[0] = (float)hv[2] / bw;
	adj[12] = (2.0f * (float)(hv[0] - b[0]) + (float)hv[2] - bw) / bw;
	adj[5] = (float)hv[3] / bh;
	adj[13] = (2.0f * (float)(hv[1] - b[1]) + (float)hv[3] - bh) / bh;
	memcpy(hv, b, sizeof(b));
	*adj_on = 1;
	return 1;
}

/* Texture bindings and GL_TEXTURE_2D of the units for a draw; an incomplete
 * texture disables texturing (ES 1.1). */
static void sync_units(void)
{
	for (int u = 0; u < MAX_UNITS; u++) {
		uint32_t name = G.unit[u].tex;
		if (H.bound[u] != name)
			host_bind(u, name);
		tex_info *t = tex_get(name);
		if (t && (t->edge_clamp || (base_filter(t->min_f) == GL_NEAREST && t->mag_f == GL_NEAREST))) {
			if (t->h_ws != GL_CLAMP_TO_EDGE || t->h_wt != GL_CLAMP_TO_EDGE) {
				host_unit(u);
				apply_params(t);
			}
		} else if (t && name < TEX_NAMES && (wrap_hint[name] & 1)) {
			uint32_t ws = (wrap_hint[name] & 2) ? GL_CLAMP_TO_EDGE : GL_REPEAT;
			uint32_t wt = (wrap_hint[name] & 4) ? GL_CLAMP_TO_EDGE : GL_REPEAT;
			if (t->h_ws != ws || t->h_wt != wt) {
				host_unit(u);
				apply_params(t);
			}
		}
		int on = G.unit[u].on && tex_complete(t);
		H.tex_on[u] = on;
	}
}

/* Bind and set up the VitaRender target of the bound framebuffer for a draw.
 * Returns 0 when it discards (an error is recorded when there is no target). */
static int prepare(target *t)
{
	if (!target_get(t)) {
		set_error(GL_INVALID_FRAMEBUFFER_OPERATION);
		return 0;
	}
	int hv[4], adj_on;
	float adj[16];
	if (!draw_viewport(t, hv, adj, &adj_on))
		return 0;                    /* scissored away: nothing to draw, no error */
	host_fb(t->host);
	if (!H.vp_ok || memcmp(hv, H.vp, sizeof(hv))) {
		glViewport(hv[0], hv[1], hv[2], hv[3]);
		memcpy(H.vp, hv, sizeof(hv));
		H.vp_ok = 1;
	}
	if (adj_on != H.adjust_on || (adj_on && memcmp(adj, H.adjust, sizeof(adj)))) {
		if (adj_on)
			memcpy(H.adjust, adj, sizeof(adj));
		H.adjust_on = adj_on;
		host_load(&G.proj);
	}
	int mask = G.cmask[0] | G.cmask[1] << 1 | G.cmask[2] << 2 | (G.cmask[3] && !t->hold) << 3;
	if (H.mask != mask) {
		glColorMask(mask & 1, (mask >> 1) & 1, (mask >> 2) & 1, (mask >> 3) & 1);
		H.mask = mask;
	}
	int depth = G.depth_test && t->depth;
	if (H.depth_on != depth) {
		host_cap(GL_DEPTH_TEST, depth);
		H.depth_on = depth;
	}
	sync_units();
	return 1;
}

/* ---- capabilities and client state ------------------------------------------ */

static volatile int cull_seen;   /* gles_cull_seen */

int gles_cull_seen(void)
{
	return cull_seen;
}

static void set_cap(uint32_t cap, int on)
{
	switch (cap) {
	case GL_BLEND: G.blend = on; host_cap(cap, on); return;
	case GL_CULL_FACE: G.cull = on; cull_seen |= on != 0; host_cap(cap, on); return;
	case GL_POLYGON_OFFSET_FILL: G.poly_fill = on; host_cap(cap, on); return;
	case GL_ALPHA_TEST: G.alpha_test = on; return;        /* applied in ES2 shader */
	case GL_LIGHTING: G.lighting = on; return;            /* tracked */
	case GL_FOG: G.fog = on; return;                      /* tracked */
	case GL_COLOR_MATERIAL: G.color_material = on; return;/* tracked */
	case GL_NORMALIZE: case GL_RESCALE_NORMAL:
		if (cap == GL_NORMALIZE)
			G.normalize = on;
		else
			G.rescale = on;
		return;
	case GL_DEPTH_TEST: G.depth_test = on; return;        /* sent per draw: targets without depth draw without */
	case GL_SCISSOR_TEST: G.scissor = on; return;         /* emulated per draw */
	case MATRIX_PALETTE_OES: G.palette = on; return;      /* blended on the CPU per draw */
	case GL_TEXTURE_2D: G.unit[G.active].on = on; return; /* sent per draw (sync_units) */
	default:
		break;
	}
	if (cap >= GL_LIGHT0 && cap < GL_LIGHT0 + MAX_LIGHTS) {
		G.light_on[cap - GL_LIGHT0] = (uint8_t)on;
		return;
	}
	for (int i = 0; i < N_TRACKED; i++)
		if (TRACKED_CAPS[i] == cap) {
			G.caps[i] = (uint8_t)on;
			const char *name = unemulated(cap);
			if (on && name)
				warn_once(WKEY(W_CAP, cap), "%s not emulated", name);
			return;
		}
	set_error(GL_INVALID_ENUM);
	warn_once(WKEY(W_CAP, cap), "glEnable/glDisable(0x%x): not a capability", (unsigned)cap);
}

void hle_glEnable(unsigned cap) { set_cap(cap, 1); }
void hle_glDisable(unsigned cap) { set_cap(cap, 0); }

/* The array kind of a client state enum, -1 when invalid. */
static int array_kind(uint32_t array)
{
	switch (array) {
	case GL_VERTEX_ARRAY: return A_VERTEX;
	case GL_NORMAL_ARRAY: return A_NORMAL;
	case GL_COLOR_ARRAY: return A_COLOR;
	case GL_TEXTURE_COORD_ARRAY: return A_TEX0 + G.client_active;
	case WEIGHT_ARRAY_OES: return A_WEIGHT;
	case MATRIX_INDEX_ARRAY_OES: return A_MATRIX;
	case POINT_SIZE_ARRAY_OES: return A_PSIZE;
	default: return -1;
	}
}

static void client_state(uint32_t array, int on)
{
	int kind = array_kind(array);
	if (kind < 0) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	client_array *a = &G.arr[kind];
	if (a->on == on)
		return;
	a->on = on;
	if (kind < HOST_ARRAYS)
		host_client(kind);
}

void hle_glEnableClientState(unsigned array) { client_state(array, 1); }
void hle_glDisableClientState(unsigned array) { client_state(array, 0); }

void hle_glClientActiveTexture(unsigned unit)
{
	int i = (int)(unit - GL_TEXTURE0);
	if (i < 0 || i >= MAX_UNITS) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.client_active = i;             /* VitaRender's client unit is chosen per call (host_cunit) */
}

/* The pointer calls (ES 1.1 2.8, OES_matrix_palette): sizes, types, strides. */
static void pointer(int kind, int size, uint32_t type, int stride, const void *ptr)
{
	int size_ok, t_ok;
	switch (kind) {
	case A_VERTEX:
		size_ok = size >= 2 && size <= 4;
		t_ok = type == GL_BYTE || type == GL_SHORT || type == GL_FIXED || type == GL_FLOAT;
		break;
	case A_NORMAL:
		size_ok = 1;
		t_ok = type == GL_BYTE || type == GL_SHORT || type == GL_FIXED || type == GL_FLOAT;
		break;
	case A_COLOR:
		size_ok = size == 4;
		t_ok = type == GL_UNSIGNED_BYTE || type == GL_FIXED || type == GL_FLOAT;
		break;
	case A_WEIGHT:
		size_ok = size >= 1 && size <= MAX_VERTEX_UNITS;
		t_ok = type == GL_FIXED || type == GL_FLOAT;
		break;
	case A_MATRIX:
		size_ok = size >= 1 && size <= MAX_VERTEX_UNITS;
		t_ok = type == GL_UNSIGNED_BYTE;
		break;
	default:                         /* texture coordinates */
		size_ok = size >= 2 && size <= 4;
		t_ok = type == GL_BYTE || type == GL_SHORT || type == GL_FIXED || type == GL_FLOAT;
		break;
	}
	if (stride < 0 || !size_ok) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	if (!t_ok) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	client_array *a = &G.arr[kind];
	a->size = size;
	a->type = type;
	a->stride = stride;
	a->ptr = (uintptr_t)ptr;
	a->buf = G.array_buffer;
	if (kind < HOST_ARRAYS) {
		if (H.lazy_ptrs)
			H.ptr_dirty |= 1u << kind;   /* sent before a draw that is not batched */
		else
			host_pointer(kind);
	}
}

void hle_glVertexPointer(int size, unsigned type, int stride, void *ptr) { pointer(A_VERTEX, size, type, stride, ptr); }
void hle_glNormalPointer(unsigned type, int stride, void *ptr) { pointer(A_NORMAL, 3, type, stride, ptr); }
void hle_glColorPointer(int size, unsigned type, int stride, void *ptr) { pointer(A_COLOR, size, type, stride, ptr); }
void hle_glTexCoordPointer(int size, unsigned type, int stride, void *ptr)
{
	pointer(A_TEX0 + G.client_active, size, type, stride, ptr);
}
void hle_glWeightPointerOES(int size, unsigned type, int stride, void *ptr) { pointer(A_WEIGHT, size, type, stride, ptr); }
void hle_glMatrixIndexPointerOES(int size, unsigned type, int stride, void *ptr)
{
	pointer(A_MATRIX, size, type, stride, ptr);
}

/* ---- buffer objects ------------------------------------------------------------- */

/* The lowest free name of a table (framebuffers 0, renderbuffers 1, buffers 2). */
static uint32_t free_name(int which)
{
	uint32_t n = which == 0 ? nfbos : which == 1 ? nrbos : nbufs, name = 1;
	while (name < n && (which == 0 ? fbos[name].made : which == 1 ? rbos[name].made : bufs[name].made))
		name++;
	return name;
}

void hle_glGenBuffers(int n, void *ptr)
{
	if (n < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	for (int i = 0; i < n; i++) {
		uint32_t name = free_name(2);
		if (!buf_make(name)) {
			warn_once(WKEY(W_NAME, 4), "out of buffer names");
			name = 0;
		}
		wr32((char *)ptr + 4 * i, name);
	}
}

/* The buffer bound to `target`, through its binding variable. */
static uint32_t *buffer_binding(uint32_t target)
{
	return target == GL_ARRAY_BUFFER ? &G.array_buffer : target == GL_ELEMENT_ARRAY_BUFFER ? &G.element_buffer : NULL;
}

void hle_glBindBuffer(unsigned target, unsigned name)
{
	uint32_t *binding = buffer_binding(target);
	if (!binding) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (name && !buf_get(name) && !buf_make(name)) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	*binding = name;                 /* VitaRender's binding follows when it matters (host_abuf/host_ebuf) */
}

/* Bind b on VitaRender's `target`, for VitaRender's buffer calls. */
static void host_buffer(uint32_t target, const buf_info *b)
{
	if (target == GL_ARRAY_BUFFER)
		host_abuf(b->host);
	else
		host_ebuf(b->host);
}

void hle_glBufferData(unsigned target, int size, void *data, unsigned usage)
{
	uint32_t *binding = buffer_binding(target);
	if (!binding || (usage != GL_STATIC_DRAW && usage != GL_DYNAMIC_DRAW)) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (size < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	buf_info *b = buf_get(*binding);
	if (!b) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	uint8_t *copy = size ? realloc(b->data, (size_t)size) : NULL;
	if (size && !copy) {
		set_error(GL_OUT_OF_MEMORY);
		return;
	}
	if (!size)
		free(b->data);
	b->data = copy;
	b->size = (uint32_t)size;
	b->usage = usage;
	if (!size)
		return;
	if (data)
		memcpy(copy, data, (size_t)size);
	else
		memset(copy, 0, (size_t)size);
	host_buffer(target, b);
	glBufferData(target, size, copy, usage);
}

void hle_glBufferSubData(unsigned target, int offset, int size, void *data)
{
	uint32_t *binding = buffer_binding(target);
	if (!binding) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	buf_info *b = buf_get(*binding);
	if (!b) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	if (offset < 0 || size < 0 || (uint32_t)offset + (uint32_t)size > b->size) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	if (!size || !data)
		return;
	memcpy(b->data + offset, data, (size_t)size);
	host_buffer(target, b);
	glBufferSubData(target, offset, size, data);
}

void hle_glDeleteBuffers(int n, void *ptr)
{
	if (n < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	for (int i = 0; i < n; i++) {
		uint32_t name = rd32((char *)ptr + 4 * i);
		buf_info *b = buf_get(name);
		if (!b)
			continue;
		/* bindings to it revert to 0 (ES 1.1 2.9), the arrays that read it included */
		if (G.array_buffer == name)
			G.array_buffer = 0;
		if (G.element_buffer == name)
			G.element_buffer = 0;
		for (int k = 0; k < N_ARRAYS; k++)
			if (G.arr[k].buf == name) {
				G.arr[k].buf = 0;
				G.arr[k].ptr = 0;
				if (k < HOST_ARRAYS)
					host_pointer(k);
			}
		if (H.abuf == b->host)
			host_abuf(0);
		if (H.ebuf == b->host)
			host_ebuf(0);
		GLuint host = b->host;
		glDeleteBuffers(1, &host);
		free(b->data);
		memset(b, 0, sizeof(*b));
	}
}

/* ---- matrices (entry points) --------------------------------------------------- */

void hle_glMatrixMode(unsigned mode)
{
	if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE && mode != MATRIX_PALETTE_OES) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.mode = mode;
}

/* The matrix the matrix calls act on. */
static float *cur_matrix(void)
{
	if (G.mode == MATRIX_PALETTE_OES)
		return G.pal[G.cur_pal];
	mstack *s = cur_stack();
	return s->m[s->d];
}

/* After the current matrix changed: send it, or note a new palette. */
static void matrix_changed(void)
{
	if (G.mode == MATRIX_PALETTE_OES)
		G.pal_gen++;
	else
		host_load(cur_stack());
}

void hle_glLoadIdentity(void)
{
	mat_identity(cur_matrix());
	matrix_changed();
}

void hle_glLoadMatrixf(void *m)
{
	memcpy(cur_matrix(), m, 16 * sizeof(float));
	matrix_changed();
}

void hle_glMultMatrixf(void *m)
{
	float b[16];
	memcpy(b, m, sizeof(b));
	float *a = cur_matrix();
	mat_mul(a, a, b);
	matrix_changed();
}

void hle_glTranslatef(float x, float y, float z)
{
	float t[16];
	mat_identity(t);
	t[12] = x;
	t[13] = y;
	t[14] = z;
	float *a = cur_matrix();
	mat_mul(a, a, t);
	matrix_changed();
}

void hle_glScalef(float x, float y, float z)
{
	float s[16];
	mat_identity(s);
	s[0] = x;
	s[5] = y;
	s[10] = z;
	float *a = cur_matrix();
	mat_mul(a, a, s);
	matrix_changed();
}

void hle_glRotatef(float angle, float x, float y, float z)
{
	float len = sqrtf(x * x + y * y + z * z), r[16];
	mat_identity(r);
	if (len > 0.0f) {
		x /= len;
		y /= len;
		z /= len;
		float rad = angle * (float)(M_PI / 180.0), c = cosf(rad), s = sinf(rad), k = 1.0f - c;
		r[0] = x * x * k + c;
		r[1] = y * x * k + z * s;
		r[2] = x * z * k - y * s;
		r[4] = x * y * k - z * s;
		r[5] = y * y * k + c;
		r[6] = y * z * k + x * s;
		r[8] = x * z * k + y * s;
		r[9] = y * z * k - x * s;
		r[10] = z * z * k + c;
	}
	float *a = cur_matrix();
	mat_mul(a, a, r);
	matrix_changed();
}

void hle_glPushMatrix(void)
{
	if (G.mode == MATRIX_PALETTE_OES) {
		set_error(GL_INVALID_OPERATION);   /* the palette has no stack */
		return;
	}
	mstack *s = cur_stack();
	if (s->d + 1 >= s->max) {
		set_error(GL_STACK_OVERFLOW);
		return;
	}
	memcpy(s->m[s->d + 1], s->m[s->d], 16 * sizeof(float));
	s->d++;                          /* same top: nothing to send */
}

void hle_glPopMatrix(void)
{
	if (G.mode == MATRIX_PALETTE_OES) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	mstack *s = cur_stack();
	if (s->d == 0) {
		set_error(GL_STACK_UNDERFLOW);
		return;
	}
	s->d--;
	host_load(s);
}

void hle_glCurrentPaletteMatrixOES(unsigned index)
{
	if (index >= MAX_PALETTE) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	G.cur_pal = (int)index;
}

void hle_glLoadPaletteFromModelViewMatrixOES(void)
{
	memcpy(G.pal[G.cur_pal], G.mv.m[G.mv.d], 16 * sizeof(float));
	G.pal_gen++;
}

/* ---- fixed-function state --------------------------------------------------------- */

static int blend_factor_ok(uint32_t f) { return f == GL_ZERO || f == GL_ONE || (f >= 0x300 && f <= 0x308); }

void hle_glBlendFunc(unsigned s, unsigned d)
{
	if (!blend_factor_ok(s) || !blend_factor_ok(d) || d == GL_SRC_ALPHA_SATURATE) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (s == G.blend_src && d == G.blend_dst)
		return;
	G.blend_src = s;
	G.blend_dst = d;
	glBlendFunc(s, d);
}

static int compare_func_ok(uint32_t f) { return f >= GL_NEVER && f <= GL_ALWAYS; }

void hle_glAlphaFunc(unsigned func, float ref)
{
	if (!compare_func_ok(func)) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.alpha_func = func;
	G.alpha_ref = clamp01(ref);      /* GL clamps it to [0, 1]; applied in ES2 shader */
}

void hle_glDepthFunc(unsigned func)
{
	if (!compare_func_ok(func)) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.depth_func = func;
	glDepthFunc(func);
}

void hle_glDepthMask(unsigned char flag)
{
	G.depth_mask = flag != 0;
	glDepthMask(flag ? GL_TRUE : GL_FALSE);
}

void hle_glColorMask(unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
	G.cmask[0] = r != 0;
	G.cmask[1] = g != 0;
	G.cmask[2] = b != 0;
	G.cmask[3] = a != 0;             /* sent per draw, with the target's alpha hold */
}

void hle_glCullFace(unsigned mode)
{
	if (mode != GL_FRONT && mode != GL_BACK && mode != GL_FRONT_AND_BACK) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.cull_mode = mode;
	glCullFace(mode);
}

void hle_glFrontFace(unsigned mode)
{
	if (mode != GL_CW && mode != GL_CCW) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.front_face = mode;
	glFrontFace(mode);
}

void hle_glShadeModel(unsigned mode)
{
	if (mode != GL_FLAT && mode != GL_SMOOTH) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.shade_model = mode;
}

void hle_glPolygonOffset(float factor, float units)
{
	G.poly_factor = factor;
	G.poly_units = units;
	glPolygonOffset(factor, units);
}

void hle_glScissor(int x, int y, int w, int h)
{
	if (w < 0 || h < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	G.scissor_box[0] = x;
	G.scissor_box[1] = y;
	G.scissor_box[2] = w < MAX_VP ? w : MAX_VP;
	G.scissor_box[3] = h < MAX_VP ? h : MAX_VP;
	G.scissor_set = 1;               /* emulated per draw (draw_viewport) */
}

void hle_glColor4f(float r, float g, float b, float a)
{
	G.color[0] = r;
	G.color[1] = g;
	G.color[2] = b;
	G.color[3] = a;
}

void hle_glHint(unsigned target, unsigned mode)
{
	static const uint32_t targets[5] = { GL_PERSPECTIVE_CORRECTION_HINT, HINT_POINT_SMOOTH, HINT_LINE_SMOOTH, HINT_FOG,
		HINT_GENERATE_MIPMAP };
	if (mode != GL_FASTEST && mode != GL_NICEST && mode != GL_DONT_CARE) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	for (int i = 0; i < 5; i++)
		if (targets[i] == target) {
			G.hint[i] = mode;        /* tracked only (see the header) */
			return;
		}
	set_error(GL_INVALID_ENUM);
}

void hle_glPixelStorei(unsigned pname, int param)
{
	if (pname != GL_UNPACK_ALIGNMENT && pname != GL_PACK_ALIGNMENT) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (param != 1 && param != 2 && param != 4 && param != 8) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	if (pname == GL_UNPACK_ALIGNMENT)
		G.unpack_align = param;      /* applied by the uploads (rows are repacked) */
	else
		G.pack_align = param;
}

void hle_glFlush(void)
{
	/* nothing: VitaRender's glFlush ends the render pass, and the depth buffer with it */
}

/* ---- lighting, materials, fog ----------------------------------------------------- */

static void light_param(uint32_t light, uint32_t pname, const float *p, int vector)
{
	int i = (int)(light - GL_LIGHT0);
	if (i < 0 || i >= MAX_LIGHTS) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	switch (pname) {
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_POSITION:
		if (!vector)
			break;
		return;
	case GL_SPOT_DIRECTION:
		if (!vector)
			break;
		{
			const float *m = G.mv.m[G.mv.d];
			for (int r = 0; r < 3; r++)
				G.spot_dir[i][r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2];
		}
		return;
	case GL_SPOT_EXPONENT:
		if (p[0] < 0.0f || p[0] > 128.0f) {
			set_error(GL_INVALID_VALUE);
			return;
		}
		G.spot_exp[i] = p[0];
		return;
	case GL_SPOT_CUTOFF:
		if ((p[0] < 0.0f || p[0] > 90.0f) && p[0] != 180.0f) {
			set_error(GL_INVALID_VALUE);
			return;
		}
		G.spot_cutoff[i] = p[0];
		if (p[0] != 180.0f)
			warn_once(WKEY(W_FEATURE, 1), "spot lights drawn as point lights");
		return;
	case GL_CONSTANT_ATTENUATION: case GL_LINEAR_ATTENUATION: case GL_QUADRATIC_ATTENUATION:
		if (p[0] < 0.0f) {
			set_error(GL_INVALID_VALUE);
			return;
		}
		return;
	default:
		break;
	}
	set_error(GL_INVALID_ENUM);
}

void hle_glLightf(unsigned light, unsigned pname, float param) { light_param(light, pname, &param, 0); }

void hle_glLightfv(unsigned light, unsigned pname, void *params)
{
	float v[4] = { 0 };
	int n = pname == GL_SPOT_DIRECTION ? 3 : (pname >= GL_AMBIENT && pname <= GL_POSITION) ? 4 : 1;
	for (int i = 0; i < n; i++)
		v[i] = rdf(params, i);
	light_param(light, pname, v, 1);
}

static void two_side(float v)
{
	G.two_side = v != 0.0f;
	if (G.two_side)
		warn_once(WKEY(W_FEATURE, 2), "two-sided lighting not emulated");
}

void hle_glLightModelf(unsigned pname, float param)
{
	if (pname != GL_LIGHT_MODEL_TWO_SIDE) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	two_side(param);
}

void hle_glLightModelfv(unsigned pname, void *params)
{
	if (pname == GL_LIGHT_MODEL_TWO_SIDE) {
		two_side(rdf(params, 0));
		return;
	}
	if (pname != GL_LIGHT_MODEL_AMBIENT) {
		set_error(GL_INVALID_ENUM);
		return;
	}
}

static void shininess(float v)
{
	if (v < 0.0f || v > 128.0f) {
		set_error(GL_INVALID_VALUE);
		return;
	}
}

void hle_glMaterialf(unsigned face, unsigned pname, float param)
{
	if (face != GL_FRONT_AND_BACK || pname != GL_SHININESS) {   /* ES 1.1: both faces only */
		set_error(GL_INVALID_ENUM);
		return;
	}
	shininess(param);
}

void hle_glMaterialfv(unsigned face, unsigned pname, void *params)
{
	if (face != GL_FRONT_AND_BACK) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	switch (pname) {
	case GL_SHININESS:
		shininess(rdf(params, 0));
		return;
	case GL_AMBIENT: case GL_DIFFUSE: case GL_SPECULAR: case GL_EMISSION: case GL_AMBIENT_AND_DIFFUSE:
		return;
	default:
		set_error(GL_INVALID_ENUM);
	}
}

static void fog_param(uint32_t pname, const float *p, int vector)
{
	switch (pname) {
	case GL_FOG_MODE: {
		uint32_t m = f2enum(p[0]);       /* caller may pass enum as float */
		if (m != GL_LINEAR && m != GL_EXP && m != GL_EXP2) {
			set_error(GL_INVALID_ENUM);
			return;
		}
		return;
	}
	case GL_FOG_DENSITY:
		if (p[0] < 0.0f) {
			set_error(GL_INVALID_VALUE);
			return;
		}
		return;
	case GL_FOG_START: case GL_FOG_END:
		return;
	case GL_FOG_COLOR:
		if (vector)
			return;
		break;
	default:
		break;
	}
	set_error(GL_INVALID_ENUM);
}

void hle_glFogf(unsigned pname, float param) { fog_param(pname, &param, 0); }

void hle_glFogfv(unsigned pname, void *params)
{
	float v[4] = { rdf(params, 0), 0, 0, 0 };
	if (pname == GL_FOG_COLOR)
		for (int i = 1; i < 4; i++)
			v[i] = rdf(params, i);
	fog_param(pname, v, 1);
}

/* ---- texture environment ---------------------------------------------------------- */

static int env_param_ok(uint32_t pname, uint32_t v)
{
	switch (pname) {
	case GL_TEXTURE_ENV_MODE:
		return v == GL_MODULATE || v == GL_DECAL || v == GL_BLEND || v == GL_ADD || v == GL_REPLACE || v == GL_COMBINE;
	case GL_COMBINE_RGB:
		if (v == GL_DOT3_RGB || v == GL_DOT3_RGBA)
			return 1;
		/* fall through */
	case GL_COMBINE_ALPHA:
		return v == GL_REPLACE || v == GL_MODULATE || v == GL_ADD || v == GL_ADD_SIGNED || v == GL_INTERPOLATE
		    || v == GL_SUBTRACT;
	case GL_SRC0_RGB: case GL_SRC1_RGB: case GL_SRC2_RGB: case GL_SRC0_ALPHA: case GL_SRC1_ALPHA: case GL_SRC2_ALPHA:
		return v == GL_TEXTURE || v == GL_CONSTANT || v == GL_PRIMARY_COLOR || v == GL_PREVIOUS;
	case GL_OPERAND0_RGB: case GL_OPERAND1_RGB: case GL_OPERAND2_RGB:
		if (v == GL_SRC_COLOR || v == GL_ONE_MINUS_SRC_COLOR)
			return 1;
		/* fall through */
	case GL_OPERAND0_ALPHA: case GL_OPERAND1_ALPHA: case GL_OPERAND2_ALPHA:
		return v == GL_SRC_ALPHA || v == GL_ONE_MINUS_SRC_ALPHA;
	default:
		return -1;                   /* not an enum parameter */
	}
}

static void tex_env(uint32_t target, uint32_t pname, const float *p, int vector)
{
	int u = G.active;
	if (target == GL_TEXTURE_FILTER_CONTROL) {   /* EXT_texture_lod_bias */
		if (pname != GL_TEXTURE_LOD_BIAS) {
			set_error(GL_INVALID_ENUM);
			return;
		}
		G.unit[u].lod_bias = p[0];
		if (p[0] != 0.0f)
			warn_once(WKEY(W_FEATURE, 3), "texture LOD bias tracked only");
		return;
	}
	if (target == POINT_SPRITE_OES) {
		if (pname != GL_COORD_REPLACE_OES)
			set_error(GL_INVALID_ENUM);
		return;
	}
	if (target != GL_TEXTURE_ENV) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (pname == GL_TEXTURE_ENV_COLOR) {
		if (!vector) {
			set_error(GL_INVALID_ENUM);
			return;
		}
		return;
	}
	if (pname == GL_RGB_SCALE || pname == GL_ALPHA_SCALE) {
		if (p[0] != 1.0f && p[0] != 2.0f && p[0] != 4.0f) {
			set_error(GL_INVALID_VALUE);
			return;
		}
		return;
	}
	uint32_t v = f2enum(p[0]);       /* the HAL passes enums as floats (glTexEnvf) */
	if (env_param_ok(pname, v) <= 0) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (pname == GL_TEXTURE_ENV_MODE)
		G.unit[u].env_mode = v;
}

void hle_glTexEnvf(unsigned target, unsigned pname, float param) { tex_env(target, pname, &param, 0); }

void hle_glTexEnvfv(unsigned target, unsigned pname, void *params)
{
	float v[4] = { rdf(params, 0), 0, 0, 0 };
	if (pname == GL_TEXTURE_ENV_COLOR)
		for (int i = 1; i < 4; i++)
			v[i] = rdf(params, i);
	tex_env(target, pname, v, 1);
}

/* ---- clear and viewport -------------------------------------------------------- */

/*
 * glClear: a quad over the cleared rectangle (the target, or the scissor box),
 * drawn without blending, texturing, lighting or tests, the depth buffer
 * written with GL_ALWAYS at z 1 (the clear depth: glClearDepthf is not
 * imported), then the mirrored state again. VitaRender's own glClear (a
 * precomputed draw) leaves the image untouched in Vita3K, and the quad clears on the console alike. GL's masks hold:
 * colors as glColorMask has them (the HAL unmasks them first), the depth
 * buffer only with glDepthMask on; the held alpha is written 1.
 */
static void clear_quad(const target *t, int color, int depth)
{
	int r[4] = { 0, 0, scale_coord(t->w, t->sx), scale_coord(t->h, t->sy) };
	if (G.scissor) {
		int b[4];
		scale_rect(G.scissor_box, t->sx, t->sy, b);
		if (!clip_rect(r, b))
			return;
	}
	host_fb(t->host);
	glViewport(r[0], r[1], r[2], r[3]);
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE);
	glDisable(GL_POLYGON_OFFSET_FILL);
	if (depth) {
		glEnable(GL_DEPTH_TEST);
		glDepthFunc(GL_ALWAYS);
		glDepthMask(GL_TRUE);
	} else
		glDisable(GL_DEPTH_TEST);
	if (color)
		glColorMask(G.cmask[0], G.cmask[1], G.cmask[2], t->hold ? GL_TRUE : G.cmask[3]);
	else
		glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	const float ccol[4] = { G.clear[0], G.clear[1], G.clear[2], t->hold ? 1.0f : G.clear[3] };
	float z = 2.0f * G.clear_depth - 1.0f;      /* glClearDepthf, 1 by default */
	const float at_depth[12] = { -1.0f, -1.0f, z, 1.0f, -1.0f, z, -1.0f, 1.0f, z, 1.0f, 1.0f, z };
	host_abuf(0);
	vrenFfpSetMvpMatrix(IDENTITY);
	vrenFfpSetTexMatrix0(NULL);
	vrenFfpColor4f(ccol[0], ccol[1], ccol[2], ccol[3]);
	vrenFfpSetAlphaTest(false);
	H.ffp_mvp_gen = 0;
	H.ffp_tex_gen = 0;
	if (vrenFfpPrepareBind(false, false, false, false, NULL)) {
		H.attr_mask = 1u;
		glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, at_depth);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	}
	host_resync();
}

void hle_glClearColor(float r, float g, float b, float a)
{
	G.clear[0] = clamp01(r);
	G.clear[1] = clamp01(g);
	G.clear[2] = clamp01(b);
	G.clear[3] = clamp01(a);
}

void hle_glClear(unsigned mask)
{
	if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	target t;
	if (!target_get(&t)) {
		set_error(GL_INVALID_FRAMEBUFFER_OPERATION);
		return;
	}
	int color = (mask & GL_COLOR_BUFFER_BIT) && (G.cmask[0] || G.cmask[1] || G.cmask[2] || G.cmask[3] || t.hold);
	int depth = (mask & GL_DEPTH_BUFFER_BIT) && G.depth_mask && t.depth;   /* there is no stencil buffer */
	if (color || depth)
		clear_quad(&t, color, depth);
}

void hle_glViewport(int x, int y, int w, int h)
{
	if (w < 0 || h < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	G.vp[0] = x;
	G.vp[1] = y;
	G.vp[2] = w < MAX_VP ? w : MAX_VP;
	G.vp[3] = h < MAX_VP ? h : MAX_VP;
	G.vp_set = 1;                    /* sent by prepare, for the target of the draw */
}

/* ---- queries ------------------------------------------------------------------ */

unsigned hle_glGetError(void)
{
	uint32_t e = G.err;
	G.err = 0;
	return e;
}

/* The compressed formats glCompressedTexImage2D takes (GL_COMPRESSED_TEXTURE_FORMATS). */
static const uint32_t COMPRESSED[] = {
	0x8B90, 0x8B91, 0x8B92, 0x8B93, 0x8B94, 0x8B95, 0x8B96, 0x8B97, 0x8B98, 0x8B99,   /* PALETTE4/8 */
	0x8C00, 0x8C01, 0x8C02, 0x8C03,                                                   /* PVRTC */
	0x8D64,                                                                           /* ETC1_RGB8_OES */
};
#define N_COMPRESSED ((int)(sizeof(COMPRESSED) / sizeof(COMPRESSED[0])))

/* Color channel sizes and depth size of the current draw target. */
static void target_bits(int b[4], int *depth)
{
	*depth = 0;
	if (G.fb == 0) {
		format_bits(G.drawable.rb ? G.drawable.fmt : GL_RGB565, b);
		return;
	}
	fbo_info *f = fbo_get(G.fb);
	const attachment *c = f ? &f->color : NULL;
	if (!c || c->kind == ATT_NONE) {
		format_bits(0, b);
	} else if (c->kind == ATT_RB) {
		rbo_info *r = rbo_get(c->name);
		format_bits(r && r->storage ? r->fmt : 0, b);
	} else {
		tex_info *t = tex_get(c->name);
		format_bits(t ? target_format(t) : 0, b);
	}
	if (fbo_has_depth(f)) {
		rbo_info *r = rbo_get(f->depth.name);
		*depth = r->fmt == GL_DEPTH_COMPONENT16 ? 16 : 24;
	}
}

static int array_query(int kind, int what, int32_t *v)
{
	client_array *a = &G.arr[kind];
	v[0] = what == 0 ? a->size : what == 1 ? (int32_t)a->type : what == 2 ? a->stride : (int32_t)a->buf;
	return 1;
}

/* Values of an integer query into v (up to 16); the count, or -1 for an unknown pname. */
static int query_int(uint32_t p, int32_t *v)
{
	switch (p) {
	case 0x0be0: v[0] = (int32_t)G.blend_dst; return 1;        /* BLEND_DST */
	case 0x0be1: v[0] = (int32_t)G.blend_src; return 1;        /* BLEND_SRC */
	case 0x0d33: case 0x84e8: v[0] = MAX_TEX; return 1;        /* MAX_TEXTURE_SIZE, MAX_RENDERBUFFER_SIZE */
	case 0x0ba2: memcpy(v, G.vp, 4 * sizeof(int32_t)); return 4;   /* VIEWPORT: the game's numbers */
	case 0x0c10: memcpy(v, G.scissor_box, 4 * sizeof(int32_t)); return 4;   /* SCISSOR_BOX */
	case 0x0d3a: v[0] = v[1] = MAX_VP; return 2;               /* MAX_VIEWPORT_DIMS */
	case 0x8ca6: v[0] = (int32_t)G.fb; return 1;               /* FRAMEBUFFER_BINDING */
	case 0x8ca7: v[0] = (int32_t)G.rb; return 1;               /* RENDERBUFFER_BINDING */
	case 0x8894: v[0] = (int32_t)G.array_buffer; return 1;     /* ARRAY_BUFFER_BINDING */
	case 0x8895: v[0] = (int32_t)G.element_buffer; return 1;   /* ELEMENT_ARRAY_BUFFER_BINDING */
	case 0x8069: v[0] = (int32_t)G.unit[G.active].tex; return 1;   /* TEXTURE_BINDING_2D */
	case 0x0ba0: v[0] = (int32_t)G.mode; return 1;             /* MATRIX_MODE */
	case 0x0ba3: v[0] = G.mv.d + 1; return 1;                  /* MODELVIEW_STACK_DEPTH */
	case 0x0ba4: v[0] = G.proj.d + 1; return 1;                /* PROJECTION_STACK_DEPTH */
	case 0x0ba5: v[0] = G.tex[G.active].d + 1; return 1;       /* TEXTURE_STACK_DEPTH */
	case 0x0d36: v[0] = MV_DEPTH; return 1;
	case 0x0d38: v[0] = PROJ_DEPTH; return 1;
	case 0x0d39: v[0] = TEX_DEPTH; return 1;
	case 0x84e2: v[0] = MAX_UNITS; return 1;                   /* MAX_TEXTURE_UNITS */
	case 0x84e0: v[0] = GL_TEXTURE0 + G.active; return 1;      /* ACTIVE_TEXTURE */
	case 0x84e1: v[0] = GL_TEXTURE0 + G.client_active; return 1;   /* CLIENT_ACTIVE_TEXTURE */
	case MAX_PALETTE_MATRICES_OES: v[0] = MAX_PALETTE; return 1;
	case MAX_VERTEX_UNITS_OES: v[0] = MAX_VERTEX_UNITS; return 1;
	case CURRENT_PALETTE_MATRIX_OES: v[0] = G.cur_pal; return 1;
	case 0x0d52: case 0x0d53: case 0x0d54: case 0x0d55: case 0x0d56: {   /* RED..ALPHA_BITS, DEPTH_BITS */
		int b[4], d;
		target_bits(b, &d);
		v[0] = p == 0x0d56 ? d : b[p - 0x0d52];
		return 1;
	}
	case 0x0d57: v[0] = 0; return 1;                           /* STENCIL_BITS */
	case 0x0d50: v[0] = 4; return 1;                           /* SUBPIXEL_BITS */
	case 0x0d31: v[0] = MAX_LIGHTS; return 1;                  /* MAX_LIGHTS */
	case 0x0d32: v[0] = 6; return 1;                           /* MAX_CLIP_PLANES */
	case 0x0cf5: v[0] = G.unpack_align; return 1;              /* UNPACK_ALIGNMENT */
	case 0x0d05: v[0] = G.pack_align; return 1;                /* PACK_ALIGNMENT */
	case 0x0c22:                                               /* COLOR_CLEAR_VALUE */
		for (int i = 0; i < 4; i++)
			v[i] = (int32_t)floor((4294967295.0 * G.clear[i] - 1.0) / 2.0 + 0.5);
		return 4;
	case 0x0c23: for (int i = 0; i < 4; i++) v[i] = G.cmask[i]; return 4;   /* COLOR_WRITEMASK */
	case 0x0b72: v[0] = G.depth_mask; return 1;                /* DEPTH_WRITEMASK */
	case 0x0b74: v[0] = (int32_t)G.depth_func; return 1;       /* DEPTH_FUNC */
	case 0x0bc1: v[0] = (int32_t)G.alpha_func; return 1;       /* ALPHA_TEST_FUNC */
	case 0x0b45: v[0] = (int32_t)G.cull_mode; return 1;        /* CULL_FACE_MODE */
	case 0x0b46: v[0] = (int32_t)G.front_face; return 1;       /* FRONT_FACE */
	case 0x0b54: v[0] = (int32_t)G.shade_model; return 1;      /* SHADE_MODEL */
	case 0x0c50: v[0] = (int32_t)G.hint[0]; return 1;          /* the hints */
	case 0x0c51: v[0] = (int32_t)G.hint[1]; return 1;
	case 0x0c52: v[0] = (int32_t)G.hint[2]; return 1;
	case 0x0c54: v[0] = (int32_t)G.hint[3]; return 1;
	case 0x8192: v[0] = (int32_t)G.hint[4]; return 1;
	case 0x8b9a: v[0] = GL_UNSIGNED_BYTE; return 1;            /* IMPLEMENTATION_COLOR_READ_TYPE_OES */
	case 0x8b9b: v[0] = GL_RGBA; return 1;                     /* IMPLEMENTATION_COLOR_READ_FORMAT_OES */
	case 0x86a2: v[0] = N_COMPRESSED; return 1;                /* NUM_COMPRESSED_TEXTURE_FORMATS */
	case 0x86a3:                                               /* COMPRESSED_TEXTURE_FORMATS */
		for (int i = 0; i < N_COMPRESSED; i++)
			v[i] = (int32_t)COMPRESSED[i];
		return N_COMPRESSED;
	case 0x807a: return array_query(A_VERTEX, 0, v);           /* VERTEX_ARRAY_SIZE/TYPE/STRIDE/BUFFER_BINDING */
	case 0x807b: return array_query(A_VERTEX, 1, v);
	case 0x807c: return array_query(A_VERTEX, 2, v);
	case 0x8896: return array_query(A_VERTEX, 3, v);
	case 0x807e: return array_query(A_NORMAL, 1, v);
	case 0x807f: return array_query(A_NORMAL, 2, v);
	case 0x8897: return array_query(A_NORMAL, 3, v);
	case 0x8081: return array_query(A_COLOR, 0, v);
	case 0x8082: return array_query(A_COLOR, 1, v);
	case 0x8083: return array_query(A_COLOR, 2, v);
	case 0x8898: return array_query(A_COLOR, 3, v);
	case 0x8088: return array_query(A_TEX0 + G.client_active, 0, v);
	case 0x8089: return array_query(A_TEX0 + G.client_active, 1, v);
	case 0x808a: return array_query(A_TEX0 + G.client_active, 2, v);
	case 0x889a: return array_query(A_TEX0 + G.client_active, 3, v);
	case 0x86ab: return array_query(A_WEIGHT, 0, v);           /* WEIGHT_ARRAY_SIZE_OES ... */
	case 0x86a9: return array_query(A_WEIGHT, 1, v);
	case 0x86aa: return array_query(A_WEIGHT, 2, v);
	case 0x889e: return array_query(A_WEIGHT, 3, v);
	case 0x8846: return array_query(A_MATRIX, 0, v);           /* MATRIX_INDEX_ARRAY_SIZE_OES ... */
	case 0x8847: return array_query(A_MATRIX, 1, v);
	case 0x8848: return array_query(A_MATRIX, 2, v);
	case 0x8b9e: return array_query(A_MATRIX, 3, v);
	case GL_BLEND: v[0] = G.blend; return 1;
	case GL_CULL_FACE: v[0] = G.cull; return 1;
	case GL_DEPTH_TEST: v[0] = G.depth_test; return 1;
	case GL_ALPHA_TEST: v[0] = G.alpha_test; return 1;
	case GL_LIGHTING: v[0] = G.lighting; return 1;
	case GL_FOG: v[0] = G.fog; return 1;
	case GL_COLOR_MATERIAL: v[0] = G.color_material; return 1;
	case GL_NORMALIZE: v[0] = G.normalize; return 1;
	case GL_RESCALE_NORMAL: v[0] = G.rescale; return 1;
	case GL_POLYGON_OFFSET_FILL: v[0] = G.poly_fill; return 1;
	case GL_SCISSOR_TEST: v[0] = G.scissor; return 1;
	case MATRIX_PALETTE_OES: v[0] = G.palette; return 1;
	case GL_TEXTURE_2D: v[0] = G.unit[G.active].on; return 1;
	default:
		if (p >= GL_LIGHT0 && p < GL_LIGHT0 + MAX_LIGHTS) {
			v[0] = G.light_on[p - GL_LIGHT0];
			return 1;
		}
		if (array_kind(p) >= 0) {
			v[0] = G.arr[array_kind(p)].on;
			return 1;
		}
		for (int i = 0; i < N_TRACKED; i++)
			if (TRACKED_CAPS[i] == p) {
				v[0] = G.caps[i];
				return 1;
			}
		return -1;
	}
}

void hle_glGetIntegerv(unsigned pname, void *ptr)
{
	int32_t v[16];
	int n = query_int(pname, v);
	if (n < 0) {
		/* the destination is left untouched */
		set_error(GL_INVALID_ENUM);
		warn_once(WKEY(W_GETINT, pname), "glGetIntegerv(0x%x) not supported", pname);
		return;
	}
	for (int i = 0; i < n; i++)
		wr32((char *)ptr + 4 * i, (uint32_t)v[i]);
}

/* ---- textures ----------------------------------------------------------------- */

void hle_glGenTextures(int n, void *ptr)
{
	if (n < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	for (int i = 0; i < n; i++) {
		GLuint name = 0;
		glGenTextures(1, &name);
		if (!name || !tex_make(name, 1))
			warn_once(WKEY(W_NAME, 2), "out of VitaRender texture names");
		wr32((char *)ptr + 4 * i, name);
	}
}

void hle_glActiveTexture(unsigned unit)
{
	int i = (int)(unit - GL_TEXTURE0);
	if (i < 0 || i >= MAX_UNITS) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	G.active = i;                    /* VitaRender's unit is chosen per call (host_unit) */
}

void hle_glBindTexture(unsigned target, unsigned name)
{
	if (target != GL_TEXTURE_2D) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (!tex_get(name) && !tex_make(name, 0)) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	G.unit[G.active].tex = name;     /* sent per draw (sync_units) */
}

void hle_glDeleteTextures(int n, void *ptr)
{
	if (n < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	for (int i = 0; i < n; i++) {
		uint32_t name = rd32((char *)ptr + 4 * i);
		tex_info *t = tex_get(name);
		if (!name || !t)
			continue;
		for (int u = 0; u < MAX_UNITS; u++)
			if (G.unit[u].tex == name)
				G.unit[u].tex = 0;
		/* detached from the bound framebuffer only, as in GL */
		fbo_info *f = fbo_get(G.fb);
		if (f && f->color.kind == ATT_TEX && f->color.name == name)
			f->color.kind = ATT_NONE;
		GLuint host = name;
		glDeleteTextures(1, &host);
		for (int u = 0; u < MAX_UNITS; u++)
			if (H.bound[u] == name)
				H.bound[u] = UNKNOWN;
		if (name < TEX_NAMES)
			wrap_hint[name] = 0;
		t->made = 0;
	}
}

/* The texture of the active unit (binding 0 is the default texture). */
static tex_info *unit_tex(void)
{
	uint32_t name = G.unit[G.active].tex;
	tex_info *t = tex_get(name);
	return t ? t : tex_make(name, 0);
}

static void tex_param(uint32_t target, uint32_t pname, int param)
{
	if (target != GL_TEXTURE_2D) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	tex_info *t = unit_tex();
	if (!t)
		return;
	uint32_t p = (uint32_t)param, *field;
	switch (pname) {
	case GL_TEXTURE_MIN_FILTER:
		if (p != GL_NEAREST && p != GL_LINEAR && (p < GL_NEAREST_MIPMAP_NEAREST || p > GL_LINEAR_MIPMAP_LINEAR))
			goto bad;
		field = &t->min_f;
		break;
	case GL_TEXTURE_MAG_FILTER:
		if (p != GL_NEAREST && p != GL_LINEAR)
			goto bad;
		field = &t->mag_f;
		break;
	case GL_TEXTURE_WRAP_S: case GL_TEXTURE_WRAP_T:
		if (p != GL_REPEAT && p != GL_CLAMP_TO_EDGE && p != GL_MIRRORED_REPEAT)
			goto bad;
		field = pname == GL_TEXTURE_WRAP_S ? &t->wrap_s : &t->wrap_t;
		break;
	case GL_GENERATE_MIPMAP:
		t->gen_mip = param != 0;
		if (param)
			warn_once(WKEY(W_MIPMAP, 0), "GL_GENERATE_MIPMAP tracked only, level 0 sampled");
		return;
	default:
		goto bad;
	}
	/* Texture filter/wrap parameters applied lazily before each draw. */
	if (*field == p)
		return;
	*field = p;
	host_select(G.unit[G.active].tex);
	apply_params(t);
	return;
bad:
	set_error(GL_INVALID_ENUM);
}

void hle_glTexParameteri(unsigned target, unsigned pname, int param) { tex_param(target, pname, param); }
/* Handle enum values passed as floats. */
void hle_glTexParameterf(unsigned target, unsigned pname, float param)
{
	tex_param(target, pname, pname == GL_GENERATE_MIPMAP ? param != 0.0f : (int)f2enum(param));
}

/* Pixels of a w x h image whose rows are padded to GL_UNPACK_ALIGNMENT, as
 * the tight rows VitaRender reads: `pixels` itself, or *tmp (to free). */
static const void *unpack(const void *pixels, int w, int h, int bpp, void **tmp)
{
	*tmp = NULL;
	int row = w * bpp, stride = (row + G.unpack_align - 1) & ~(G.unpack_align - 1);
	if (!pixels || stride == row || h <= 1)
		return pixels;
	uint8_t *p = malloc((size_t)row * h);
	if (!p) {
		warn_once(WKEY(W_UPLOAD, 2), "repack %dx%d texture: out of memory", w, h);
		return pixels;
	}
	for (int y = 0; y < h; y++)
		memcpy(p + (size_t)y * row, (const uint8_t *)pixels + (size_t)y * stride, row);
	*tmp = p;
	return p;
}

static int px_opaque(const uint8_t *p, unsigned type, int idx)
{
	if (type == GL_UNSIGNED_BYTE)
		return p[idx * 4 + 3] > 0;
	if (type == GL_UNSIGNED_SHORT_4_4_4_4)
		return (((const uint16_t *)p)[idx] & 0xf) > 0;
	if (type == GL_UNSIGNED_SHORT_5_5_5_1)
		return (((const uint16_t *)p)[idx] & 1) > 0;
	return 0;
}

/* CREDIT.TM2 (64x16) and CREDIT2.TM2 (128x32) sit flush against x=0 and y=0
 * with transparent padding on x=w-1 and y=h-1; GL_REPEAT + GL_LINEAR wraps
 * black letter outlines onto the right and bottom edges. */
static int flush_sprite_edges(const void *src, unsigned fmt, unsigned type, int w, int h)
{
	if (!src || fmt != GL_RGBA || !((w == 64 && h == 16) || (w == 128 && h == 32)))
		return 0;
	if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT_4_4_4_4 && type != GL_UNSIGNED_SHORT_5_5_5_1)
		return 0;
	const uint8_t *p = (const uint8_t *)src;
	int lo = 0, ro = 0, to = 0, bo = 0;
	for (int y = 0; y < h; y++) {
		if (px_opaque(p, type, y * w))
			lo = 1;
		if (px_opaque(p, type, y * w + (w - 1)))
			ro = 1;
	}
	for (int x = 0; x < w; x++) {
		if (px_opaque(p, type, x))
			to = 1;
		if (px_opaque(p, type, (h - 1) * w + x))
			bo = 1;
	}
	return (lo != ro) && (to != bo);
}

void hle_glTexImage2D(unsigned target, int level, int ifmt, int w, int h, int border, unsigned fmt, unsigned type,
                      void *pixels)
{
	int bpp = texel_bytes(fmt, type);
	if (target != GL_TEXTURE_2D || !format_ok(fmt) || !type_ok(type)) {
		set_error(GL_INVALID_ENUM);
		warn_once(WKEY(W_TEXFMT, (fmt & 0xfff) << 12 | (type & 0xfff)),
		          "glTexImage2D format 0x%x type 0x%x not supported", fmt, type);
		return;
	}
	if ((unsigned)ifmt != fmt || !bpp) {     /* ES 1.1: internalformat == format */
		set_error(GL_INVALID_OPERATION);
		return;
	}
	if (level < 0 || level > 12 || w < 0 || h < 0 || w > MAX_TEX || h > MAX_TEX || border != 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	tex_info *t = unit_tex();
	if (!t)
		return;
	if (level > 0) {
		t->levels |= (uint8_t)(1u << (level < 8 ? level : 7));
		warn_once(WKEY(W_MIPMAP, 1), "mipmap levels not uploaded, level 0 sampled");
		return;
	}
	t->w = w;
	t->h = h;
	t->base = fmt;
	t->type = type;
	t->levels = 1;
	t->gen = ++tex_gen;
	t->rgb_rgba = 0;
	t->alpha_rgba = 0;
	t->compressed = 0;
	t->ps2_rt = 0;
	t->edge_clamp = 0;
	if (!w || !h)
		return;                      /* an empty image: the texture stays incomplete */
	gfx_options_load();
	int hw = w, hh = h;
	if (w == 1024 && h == 512 && !pixels && (fmt == GL_RGBA || fmt == GL_RGB) && type == GL_UNSIGNED_BYTE) {
		t->ps2_rt = 1;
		if (gfx_highres) {
			hw = PS2_RT_W;
			hh = PS2_RT_H;
			tlog("gles: PS2 scene target %dx%d -> %dx%d (544p)", w, h, hw, hh);
		}
	}
	void *tmp = NULL;
	const void *src;
	uint32_t hfmt = fmt;
	if (fmt == GL_RGB && type == GL_UNSIGNED_BYTE && !pixels) {
		/* Render target texture: RGBA storage with alpha held at 1. */
		uint32_t *p = malloc((size_t)hw * hh * 4);
		if (p) {
			for (size_t i = 0, n = (size_t)hw * hh; i < n; i++)
				p[i] = 0xff000000u;      /* r g b a = 0 0 0 255 */
		} else
			warn_once(WKEY(W_UPLOAD, 1), "RGB render target alpha: out of memory");
		src = tmp = p;
		hfmt = GL_RGBA;
		t->rgb_rgba = 1;
	} else if (fmt == GL_ALPHA && type == GL_UNSIGNED_BYTE) {
		/* VitaRender maps GL_ALPHA to U8_R000 (0,0,0,A); ES1 shaders expect (1,1,1,A).
		 * GL_LUMINANCE_ALPHA is handled natively by VitaRender (U8U8_GRRR, 2 bpp). */
		void *utmp = NULL;
		const uint8_t *up = (const uint8_t *)unpack(pixels, w, h, bpp, &utmp);
		size_t np = (size_t)hw * hh;
		uint8_t *rgba = malloc(np * 4);
		if (rgba) {
			if (!up) {
				memset(rgba, 0, np * 4);
			} else {
				for (size_t i = 0; i < np; i++) {
					rgba[4 * i + 0] = 255;
					rgba[4 * i + 1] = 255;
					rgba[4 * i + 2] = 255;
					rgba[4 * i + 3] = up[i];
				}
			}
			free(utmp);
			src = tmp = rgba;
			hfmt = GL_RGBA;
			t->alpha_rgba = 1;
		} else {
			src = up;
			tmp = utmp;
		}
	} else
		src = unpack(pixels, w, h, bpp, &tmp);
	host_select(G.unit[G.active].tex);
	if (src && !t->ps2_rt)
		t->edge_clamp = (uint8_t)flush_sprite_edges(src, hfmt, type, hw, hh);
	glTexImage2D(GL_TEXTURE_2D, 0, hfmt, hw, hh, 0, hfmt, type, src);
	free(tmp);
	apply_params(t);
}

void hle_glTexSubImage2D(unsigned target, int level, int x, int y, int w, int h, unsigned fmt, unsigned type,
                         void *pixels)
{
	int bpp = texel_bytes(fmt, type);
	if (target != GL_TEXTURE_2D || !format_ok(fmt) || !type_ok(type)) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (!bpp) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	if (level < 0 || level > 12 || x < 0 || y < 0 || w < 0 || h < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	tex_info *t = unit_tex();
	if (!t || !(t->levels & (1u << (level < 8 ? level : 7)))) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	if (level > 0)
		return;                      /* only level 0 exists on the host */
	if (t->compressed || fmt != t->base) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	if (x + w > t->w || y + h > t->h) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	if (!w || !h || !pixels)
		return;
	void *tmp = NULL;
	const void *src = unpack(pixels, w, h, bpp, &tmp);
	uint32_t hfmt = fmt;
	if (t->alpha_rgba && fmt == GL_ALPHA && type == GL_UNSIGNED_BYTE) {
		size_t np = (size_t)w * h;
		uint8_t *rgba = malloc(np * 4);
		if (rgba) {
			const uint8_t *up = (const uint8_t *)src;
			for (size_t i = 0; i < np; i++) {
				rgba[4 * i + 0] = 255;
				rgba[4 * i + 1] = 255;
				rgba[4 * i + 2] = 255;
				rgba[4 * i + 3] = up[i];
			}
			free(tmp);
			src = tmp = rgba;
			hfmt = GL_RGBA;
		}
	}
	host_select(G.unit[G.active].tex);
	if (x == 0 && y == 0 && w == t->w && h == t->h && !t->ps2_rt) {
		t->edge_clamp = (uint8_t)flush_sprite_edges(src, hfmt, type, w, h);
		if (t->edge_clamp)
			apply_params(t);
	}
	glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, hfmt, type, src);
	free(tmp);
}

/* Bits per texel and palette entry bytes of a PALETTE format; 0 when it is not one. */
static int palette_info(uint32_t fmt, int *bits, int *entry)
{
	static const uint8_t ENTRY[10] = { 3, 4, 2, 2, 2, 3, 4, 2, 2, 2 };   /* RGB8 RGBA8 R5G6B5 RGBA4 RGB5A1 */
	if (fmt < 0x8B90 || fmt > 0x8B99)
		return 0;
	*bits = fmt < 0x8B95 ? 4 : 8;
	*entry = ENTRY[fmt - 0x8B90];
	return 1;
}

/* Bytes of a PVRTC level (w x h), 0 when fmt is not PVRTC. */
static int pvrtc_size(uint32_t fmt, int w, int h)
{
	if (fmt == 0x8C00 || fmt == 0x8C02)    /* 4 bpp: 4x4 blocks, 8x8 at least */
		return ((w > 8 ? w : 8) * (h > 8 ? h : 8) * 4 + 7) / 8;
	if (fmt == 0x8C01 || fmt == 0x8C03)    /* 2 bpp: 8x4 blocks, 16x8 at least */
		return ((w > 16 ? w : 16) * (h > 8 ? h : 8) * 2 + 7) / 8;
	return 0;
}

/* Bytes of an ETC1 level (w x h, 4x4 blocks, 8 bytes/block). */
static int etc1_size(int w, int h)
{
	return ((w + 3) / 4) * ((h + 3) / 4) * 8;
}

void hle_glCompressedTexImage2D(unsigned target, int level, unsigned ifmt, int w, int h, int border, int size, void *data)
{
	int bits = 0, entry = 0, pal = palette_info(ifmt, &bits, &entry), pvr = pvrtc_size(ifmt, 1, 1) > 0;
	int etc1 = (ifmt == 0x8D64);
	if (target != GL_TEXTURE_2D || (!pal && !pvr && !etc1)) {
		set_error(GL_INVALID_ENUM);
		warn_once(WKEY(W_TEXFMT, ifmt & 0xffffff), "glCompressedTexImage2D format 0x%x not supported", ifmt);
		return;
	}
	if (w < 0 || h < 0 || w > MAX_TEX || h > MAX_TEX || border != 0 || size < 0 || (pal ? level > 0 || level < -12 : level < 0)) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	/* PALETTE: level <= 0 gives 1 - level levels after the palette (OES_compressed_paletted_texture) */
	long need;
	if (pal) {
		need = (long)(1 << bits) * entry;
		for (int l = 0; l <= -level; l++) {
			int lw = w >> l > 0 ? w >> l : 1, lh = h >> l > 0 ? h >> l : 1;
			need += ((long)lw * lh * bits + 7) / 8;
		}
	} else if (pvr)
		need = pvrtc_size(ifmt, w, h);
	else
		need = etc1_size(w, h);
	if (size < need) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	tex_info *t = unit_tex();
	if (!t)
		return;
	if ((pvr || etc1) && level > 0) {
		t->levels |= (uint8_t)(1u << (level < 8 ? level : 7));
		if (w && h && data) {
			host_select(G.unit[G.active].tex);
			glCompressedTexImage2D(GL_TEXTURE_2D, level, ifmt, w, h, 0, size, data);
			apply_params(t);
		}
		return;
	}
	t->w = w;
	t->h = h;
	t->base = ifmt;
	t->type = 0;
	t->levels = 1;
	t->gen = ++tex_gen;
	t->rgb_rgba = 0;
	t->alpha_rgba = 0;
	t->compressed = 1;
	if (!w || !h)
		return;
	if (!data) {
		warn_once(WKEY(W_UPLOAD, 3), "glCompressedTexImage2D without data: left empty");
		return;
	}
	host_select(G.unit[G.active].tex);
	glCompressedTexImage2D(GL_TEXTURE_2D, level, ifmt, w, h, 0, size, data);
	apply_params(t);
}

/* ---- framebuffers and renderbuffers ------------------------------------------- */

static void gen_names(int n, void *ptr, int fb)
{
	if (n < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	for (int i = 0; i < n; i++) {
		uint32_t name = free_name(fb ? 0 : 1);
		if (!(fb ? (void *)fbo_make(name) : (void *)rbo_make(name))) {
			warn_once(WKEY(W_NAME, 3), "out of %s names", fb ? "framebuffer" : "renderbuffer");
			name = 0;
		}
		wr32((char *)ptr + 4 * i, name);
	}
}

void hle_glGenFramebuffers(int n, void *ptr) { gen_names(n, ptr, 1); }
void hle_glGenRenderbuffers(int n, void *ptr) { gen_names(n, ptr, 0); }

void hle_glBindFramebuffer(unsigned target, unsigned name)
{
	if (target != GL_FRAMEBUFFER) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (name && !fbo_get(name) && !fbo_make(name)) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	G.fb = name;                     /* the VitaRender target is chosen per draw (prepare) */
}

void hle_glBindRenderbuffer(unsigned target, unsigned name)
{
	if (target != GL_RENDERBUFFER) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (name && !rbo_get(name) && !rbo_make(name)) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	G.rb = name;
}

void hle_glDeleteFramebuffers(int n, void *ptr)
{
	if (n < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	for (int i = 0; i < n; i++) {
		uint32_t name = rd32((char *)ptr + 4 * i);
		fbo_info *f = fbo_get(name);
		if (!f)
			continue;
		if (G.fb == name)
			G.fb = 0;
		if (f->host) {
			GLuint host = f->host;
			glDeleteFramebuffers(1, &host);
			if (H.fb == f->host)
				H.fb = UNKNOWN;
		}
		if (f->host_depth) {
			GLuint dr = f->host_depth;
			glDeleteRenderbuffers(1, &dr);
		}
		memset(f, 0, sizeof(*f));
	}
}

void hle_glDeleteRenderbuffers(int n, void *ptr)
{
	if (n < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	for (int i = 0; i < n; i++) {
		uint32_t name = rd32((char *)ptr + 4 * i);
		rbo_info *r = rbo_get(name);
		if (!r)
			continue;
		if (G.rb == name)
			G.rb = 0;
		/* detached from the bound framebuffer only, as in GL */
		fbo_info *f = fbo_get(G.fb);
		if (f) {
			attachment *att[3] = { &f->color, &f->depth, &f->stencil };
			for (int k = 0; k < 3; k++)
				if (att[k]->kind == ATT_RB && att[k]->name == name)
					att[k]->kind = ATT_NONE;
		}
		if (G.drawable.rb == name)
			G.drawable.rb = 0;
		r->made = 0;
	}
}

void hle_glRenderbufferStorage(unsigned target, unsigned ifmt, int w, int h)
{
	if (target != GL_RENDERBUFFER) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	switch (ifmt) {
	case GL_RGBA4: case GL_RGB5_A1: case GL_RGB565: case GL_RGBA8: case GL_RGB8:
	case GL_DEPTH_COMPONENT16: case 0x81A6 /* DEPTH_COMPONENT24 */: case 0x8D48 /* STENCIL_INDEX8 */:
	case GL_DEPTH24_STENCIL8:
		break;
	default:
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (w < 0 || h < 0 || w > MAX_TEX || h > MAX_TEX) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	rbo_info *r = rbo_get(G.rb);
	if (!r) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	/* CreateEGLHandle gives the depth renderbuffer the drawable's size; VitaRender
	 * makes the depth buffers itself, so this is bookkeeping only */
	r->w = w;
	r->h = h;
	r->fmt = ifmt;
	r->storage = 1;
	if (G.drawable.rb == G.rb)
		G.drawable.rb = 0;           /* storage of its own: no longer the drawable */
	if (!depth_format(ifmt) && !stencil_format(ifmt))
		warn_once(WKEY(W_FBO, 3), "color renderbuffer format 0x%x: draws to it dropped",
		          ifmt);
}

/* The bound framebuffer for an attachment call, or NULL (error recorded). */
static fbo_info *attach_target(uint32_t target, uint32_t attachment_)
{
	if (target != GL_FRAMEBUFFER || (attachment_ != GL_COLOR_ATTACHMENT0 && attachment_ != GL_DEPTH_ATTACHMENT
	    && attachment_ != GL_STENCIL_ATTACHMENT)) {
		set_error(GL_INVALID_ENUM);
		return NULL;
	}
	fbo_info *f = fbo_get(G.fb);
	if (!f)
		set_error(GL_INVALID_OPERATION);   /* framebuffer 0 has no attachments */
	return f;
}

static void set_attachment(fbo_info *f, uint32_t which, int kind, uint32_t name)
{
	attachment *a = which == GL_COLOR_ATTACHMENT0 ? &f->color : which == GL_DEPTH_ATTACHMENT ? &f->depth : &f->stencil;
	a->kind = name ? kind : ATT_NONE;
	a->name = name;
}

void hle_glFramebufferRenderbuffer(unsigned target, unsigned attachment_, unsigned rbtarget, unsigned rb)
{
	fbo_info *f = attach_target(target, attachment_);
	if (!f)
		return;
	if (rbtarget != GL_RENDERBUFFER) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (rb && !rbo_get(rb)) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	set_attachment(f, attachment_, ATT_RB, rb);
}

void hle_glFramebufferTexture2D(unsigned target, unsigned attachment_, unsigned textarget, unsigned tex, int level)
{
	fbo_info *f = attach_target(target, attachment_);
	if (!f)
		return;
	if (tex && textarget != GL_TEXTURE_2D) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (tex && !tex_get(tex)) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	if (level != 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	set_attachment(f, attachment_, ATT_TEX, tex);
}

/* Size of an attachment's image; 0 when it has none that can be rendered as
 * that attachment (color: a renderable texture, the drawable or a color
 * renderbuffer; depth and stencil: a depth or stencil renderbuffer). */
static int attachment_size(const attachment *a, int color, int *w, int *h)
{
	if (a->kind == ATT_TEX) {
		tex_info *t = tex_get(a->name);
		if (!color || !tex_complete(t) || !target_format(t))
			return 0;
		*w = t->w;
		*h = t->h;
		return 1;
	}
	if (color && G.drawable.rb && a->name == G.drawable.rb) {
		*w = G.drawable.w;
		*h = G.drawable.h;
		return 1;
	}
	rbo_info *r = rbo_get(a->name);
	if (!r || !r->storage)
		return 0;
	int is_depth = depth_format(r->fmt) || stencil_format(r->fmt);
	if (color == is_depth)
		return 0;
	*w = r->w;
	*h = r->h;
	return 1;
}

unsigned hle_glCheckFramebufferStatus(unsigned target)
{
	if (target != GL_FRAMEBUFFER) {
		set_error(GL_INVALID_ENUM);
		return 0;
	}
	if (G.fb == 0)
		return GL_FRAMEBUFFER_COMPLETE;
	fbo_info *f = fbo_get(G.fb);
	if (!f || f->color.kind == ATT_NONE)
		return GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
	int w, h, dw, dh;
	if (!attachment_size(&f->color, 1, &w, &h))
		return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
	const attachment *other[2] = { &f->depth, &f->stencil };
	for (int k = 0; k < 2; k++) {
		if (other[k]->kind == ATT_NONE)
			continue;
		if (!attachment_size(other[k], 0, &dw, &dh))
			return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
		if (dw != w || dh != h)
			return GL_FRAMEBUFFER_INCOMPLETE_DIMENSIONS;
	}
	return GL_FRAMEBUFFER_COMPLETE;
}

void hle_glGetRenderbufferParameteriv(unsigned target, unsigned pname, void *ptr)
{
	if (target != GL_RENDERBUFFER) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	rbo_info *r = rbo_get(G.rb);
	if (!r) {
		set_error(GL_INVALID_OPERATION);
		return;
	}
	int32_t v;
	if (pname == GL_RENDERBUFFER_WIDTH)
		v = r->w;
	else if (pname == GL_RENDERBUFFER_HEIGHT)
		v = r->h;
	else if (pname == GL_RENDERBUFFER_INTERNAL_FORMAT)
		v = (int32_t)r->fmt;
	else if (pname >= 0x8d50 && pname <= 0x8d53) {     /* RED..ALPHA_SIZE */
		int b[4];
		format_bits(r->storage ? r->fmt : 0, b);
		v = b[pname - 0x8d50];
	} else if (pname == 0x8d54)                        /* DEPTH_SIZE */
		v = !r->storage || !depth_format(r->fmt) ? 0 : r->fmt == GL_DEPTH_COMPONENT16 ? 16 : 24;
	else if (pname == 0x8d55)                          /* STENCIL_SIZE */
		v = r->storage && stencil_format(r->fmt) ? 8 : 0;
	else {
		set_error(GL_INVALID_ENUM);
		return;
	}
	wr32(ptr, (uint32_t)v);
}

/* ---- drawing ------------------------------------------------------------------- */

/* Vertices that make whole primitives of a draw of n (0: no geometry). */
static int whole_count(uint32_t mode, int n)
{
	switch (mode) {
	case GL_POINTS: return n;
	case GL_LINES: return n & ~1;
	case GL_LINE_LOOP: case GL_LINE_STRIP: return n >= 2 ? n : 0;
	case GL_TRIANGLES: return n - n % 3;
	default: return n >= 3 ? n : 0;   /* strip, fan */
	}
}

/* A client array pointer that cannot be client memory: a buffer offset given
 * without a buffer bound, or a deleted buffer's array (ptr 0). The game's
 * data and heap are far above 64 KiB. */
static int bad_client_pointer(const client_array *a) { return !a->buf && a->ptr < 0x10000; }

/* The arrays VitaRender reads for a draw point at memory: else the draw is
 * skipped (iOS would read whatever lies there). */
static int arrays_sane(void)
{
	for (int k = 0; k < HOST_ARRAYS; k++) {
		client_array *a = &G.arr[k];
		int used = k == A_VERTEX || (k == A_NORMAL && G.lighting) || k == A_COLOR
		        || (k >= A_TEX0 && G.unit[k - A_TEX0].on);
		if (a->on && used && bad_client_pointer(a)) {
			warn_once(WKEY(W_ARRAY, 0xffff00 | k), "%s array at 0x%x, no buffer: draws skipped",
			          array_name(k), (unsigned)a->ptr);
			return 0;
		}
	}
	return 1;
}

/* An array resolved to memory for vertices up to vmax (client memory or our
 * copy of its buffer); 0 when it has no data there. */
static int resolve_array(int kind, int vmax, skin_array *out)
{
	client_array *a = &G.arr[kind];
	int stride = array_stride(a), elem = a->size * type_bytes(a->type);
	const uint8_t *p;
	if (a->buf) {
		buf_info *b = buf_get(a->buf);
		if (!b || !b->data || a->ptr + (uint64_t)vmax * stride + elem > b->size) {
			warn_once(WKEY(W_SKIN, kind), "skinning: %s array past buffer end", array_name(kind));
			return 0;
		}
		p = b->data + a->ptr;
	} else {
		if (bad_client_pointer(a)) {
			warn_once(WKEY(W_SKIN, 8 + kind), "skinning: %s array at 0x%x, no buffer",
			          array_name(kind), (unsigned)a->ptr);
			return 0;
		}
		p = (const uint8_t *)a->ptr;
	}
	out->p = p;
	out->size = a->size;
	out->stride = stride;
	out->type = a->type;
	return 1;
}

static float *skin_pos, *skin_nrm;
static uint16_t *skin_idx;
static int skin_cap_v, skin_cap_i;
static float pal_n[MAX_PALETTE][9];
static uint32_t pal_n_gen = UNKNOWN;

static int skin_reserve(int nv, int ni)
{
	if (nv > skin_cap_v) {
		float *p = realloc(skin_pos, (size_t)nv * 4 * sizeof(float));
		if (!p)
			return 0;
		skin_pos = p;
		float *n = realloc(skin_nrm, (size_t)nv * 3 * sizeof(float));
		if (!n)
			return 0;
		skin_nrm = n;
		skin_cap_v = nv;
	}
	if (ni > skin_cap_i) {
		uint16_t *i = realloc(skin_idx, (size_t)ni * sizeof(uint16_t));
		if (!i)
			return 0;
		skin_idx = i;
		skin_cap_i = ni;
	}
	return 1;
}

static uint32_t index_at(const uint8_t *idx, uint32_t type, int i)
{
	if (type == GL_UNSIGNED_BYTE)
		return idx[i];
	if (type == GL_UNSIGNED_SHORT) {
		uint16_t v;
		memcpy(&v, idx + 2 * i, 2);
		return v;
	}
	return rd32(idx + 4 * i);
}

/*
 * A draw with GL_MATRIX_PALETTE_OES enabled (OES_matrix_palette): the vertex
 * range the draw reaches is blended on the CPU (gl/skin.c) into eye-space
 * positions and normals, which VitaRender draws with an identity modelview (the
 * projection, and the lighting, whose light positions are eye-space already,
 * stay as they are); the other arrays are moved to the range's first vertex
 * and the indices rebased onto it. idx: the draw's indices (client memory or
 * our copy of the element buffer), NULL for glDrawArrays from `first`.
 */
static void draw_skinned(uint32_t mode, int n, uint32_t itype, const uint8_t *idx, int first)
{
	int vmin = first, vmax = first + n - 1;
	if (idx) {
		vmin = 0x7fffffff;
		vmax = 0;
		for (int i = 0; i < n; i++) {
			int v = (int)index_at(idx, itype, i);
			if (v < vmin)
				vmin = v;
			if (v > vmax)
				vmax = v;
		}
	}
	int nv = vmax - vmin + 1;
	if (nv <= 0 || nv > 65536) {
		warn_once(WKEY(W_SKIN, 16), "skinning: draw of %d vertices skipped", nv);
		return;
	}
	skin_array pos, nrm, wgt, mi;
	if (!resolve_array(A_VERTEX, vmax, &pos))
		return;
	/* normals only matter to the lighting (VitaRender reads none without it) */
	int has_n = G.lighting && G.arr[A_NORMAL].on && resolve_array(A_NORMAL, vmax, &nrm);
	int has_w = G.arr[A_WEIGHT].on && resolve_array(A_WEIGHT, vmax, &wgt);
	int has_i = G.arr[A_MATRIX].on && resolve_array(A_MATRIX, vmax, &mi);
	if (!skin_reserve(nv, idx ? n : 0)) {
		warn_once(WKEY(W_SKIN, 17), "skinning: no memory for %d vertices", nv);
		return;
	}
	if (has_n && pal_n_gen != G.pal_gen) {
		for (int j = 0; j < MAX_PALETTE; j++)
			skin_normal_matrix(G.pal[j], pal_n[j]);
		pal_n_gen = G.pal_gen;
	}
	skin_vertices(&pos, has_n ? &nrm : NULL, has_w ? &wgt : NULL, has_i ? &mi : NULL, has_w ? wgt.size : 1,
	              (const float (*)[16])G.pal, (const float (*)[9])pal_n, MAX_PALETTE, vmin, nv, skin_pos,
	              has_n ? skin_nrm : NULL);
	/* VitaRender ES2: blended positions with identity modelview, other arrays from vmin */
	if (!es1_bind_arrays(vmin, 1, skin_pos))
		return;
	if (idx) {
		for (int i = 0; i < n; i++)
			skin_idx[i] = (uint16_t)(index_at(idx, itype, i) - (uint32_t)vmin);
		host_ebuf(0);
		glDrawElements(mode, n, GL_UNSIGNED_SHORT, skin_idx);
	} else
		glDrawArrays(mode, 0, n);
}

/* ---- VitaRender native auto-batching ------------------------------------------------- */

static void batch_flush(void)
{
	vrenFlushBatch();
}

static void batch_setup(void)
{
	static int checked;
	if (checked)
		return;
	checked = 1;
	FILE *off = fopen(DATA_DIR "/nobatch", "r");
	if (off) {
		fclose(off);
		vrenSetAutoBatching(false);
		tlog("gles: VitaRender auto-batching off (nobatch)");
		return;
	}
	vrenSetAutoBatching(true);
	tlog("gles: VitaRender native auto-batching on");
}

static int in_replay_draw;

void hle_glDrawArrays(unsigned mode, int first, int count)
{
	if (mode > GL_TRIANGLE_FAN) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (count < 0 || first < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	int n = whole_count(mode, count);
	if (!G.arr[A_VERTEX].on || n == 0)
		return;
	int indices = mode == GL_LINE_STRIP ? 2 * (n - 1) : mode == GL_LINE_LOOP ? 2 * n : n;
	if (indices > MAX_DRAW_INDICES) {
		warn_once(WKEY(W_DRAW, mode), "draw of %d vertices mode %u too large: skipped", n, mode);
		return;
	}
	if (!arrays_sane())
		return;
	/* Widen direct 4-vertex full-screen 2D quads (e.g. cmd 0x28-0x2d white/black
	 * flashes drawn outside gles_replay_draw) when rendering WIDE into ps2_rt. */
	client_array saved_va;
	int va_widened = 0;
	static uint8_t direct_wide_v[4 * 32];
	if (!in_replay_draw && frame_wide && gfx_widebg && G.fb && mode == GL_TRIANGLE_STRIP && n == 4 &&
	    !G.arr[A_VERTEX].buf && (G.arr[A_VERTEX].type == GL_FLOAT || G.arr[A_VERTEX].type == GL_SHORT) &&
	    G.arr[A_VERTEX].size >= 2) {
		fbo_info *fb = fbo_get(G.fb);
		tex_info *ft = fb && fb->color.kind == ATT_TEX ? tex_get(fb->color.name) : NULL;
		if (ft && ft->ps2_rt) {
			client_array *va = &G.arr[A_VERTEX];
			int elem_b = va->type == GL_FLOAT ? 4 : 2;
			int st = va->stride ? va->stride : va->size * elem_b;
			if (st >= va->size * elem_b && st <= 32) {
				const uint8_t *base = (const uint8_t *)va->ptr + (size_t)first * (size_t)st;
				float mnx = 1e9f, mxx = -1e9f, mny = 1e9f, mxy = -1e9f, mnz = 1e9f, mxz = -1e9f;
				for (int i = 0; i < 4; i++) {
					const uint8_t *q = base + i * st;
					float vx, vy, vz = 0.0f;
					if (va->type == GL_FLOAT) {
						memcpy(&vx, q, 4);
						memcpy(&vy, q + 4, 4);
						if (va->size >= 3)
							memcpy(&vz, q + 8, 4);
					} else {
						int16_t sx, sy, sz = 0;
						memcpy(&sx, q, 2);
						memcpy(&sy, q + 2, 2);
						if (va->size >= 3)
							memcpy(&sz, q + 4, 2);
						vx = (float)sx;
						vy = (float)sy;
						vz = (float)sz;
					}
					if (vx < mnx) mnx = vx;
					if (vx > mxx) mxx = vx;
					if (vy < mny) mny = vy;
					if (vy > mxy) mxy = vy;
					if (vz < mnz) mnz = vz;
					if (vz > mxz) mxz = vz;
				}
				if (mnx <= 8.0f && mxx >= 632.0f && mny <= 16.0f && mxy >= 432.0f && mxz - mnz <= 1.0f) {
					memcpy(direct_wide_v, base, (size_t)4 * (size_t)st);
					for (int i = 0; i < 4; i++) {
						uint8_t *q = direct_wide_v + i * st;
						if (va->type == GL_FLOAT) {
							float vx;
							memcpy(&vx, q, 4);
							vx = 320.0f + (vx - 320.0f) * 1.36f;
							memcpy(q, &vx, 4);
						} else {
							int16_t sx;
							memcpy(&sx, q, 2);
							sx = (int16_t)lrintf(320.0f + ((float)sx - 320.0f) * 1.36f);
							memcpy(q, &sx, 2);
						}
					}
					saved_va = *va;
					va->ptr = (uintptr_t)direct_wide_v;
					va->stride = st;
					first = 0;
					va_widened = 1;
				}
			}
		}
	}
	target t;
	if (!prepare(&t)) {
		if (va_widened)
			G.arr[A_VERTEX] = saved_va;
		return;
	}
	sync_pointers();
	if (G.palette)
		draw_skinned(mode, n, 0, NULL, first);
	else if (es1_bind_arrays(0, 0, NULL))
		glDrawArrays(mode, first, n);
	if (va_widened)
		G.arr[A_VERTEX] = saved_va;
}

/* The game's draw commands 0x21-0x27 (gles.h): each guest handler turns its
 * three client arrays on or off through one-byte caches (and only then calls
 * glEnable/DisableClientState, which flush the batch), sets two or three
 * pointers into one array of records and draws a strip (a line loop for
 * 0x21) of n vertices from 0. Here it is one call under one HLE lock instead
 * of four to seven imports. */
static const struct {
	uint8_t vsize, stride, coff, toff, tex, mode;
	uint16_t vtype;
} RDRAW[7] = {
	{ 2, 8, 4, 0, 0, GL_LINE_LOOP, GL_SHORT },        /* 0x21 */
	{ 2, 8, 4, 0, 0, GL_TRIANGLE_STRIP, GL_SHORT },   /* 0x22 */
	{ 3, 12, 8, 0, 0, GL_TRIANGLE_STRIP, GL_SHORT },  /* 0x23 */
	{ 3, 16, 12, 0, 0, GL_TRIANGLE_STRIP, GL_FLOAT }, /* 0x24 */
	{ 2, 16, 4, 8, 1, GL_TRIANGLE_STRIP, GL_SHORT },  /* 0x25 */
	{ 3, 20, 8, 12, 1, GL_TRIANGLE_STRIP, GL_SHORT }, /* 0x26 */
	{ 3, 24, 12, 16, 1, GL_TRIANGLE_STRIP, GL_FLOAT },/* 0x27 */
};

int mvc2_gs_strip_w(uintptr_t ptr, int n, float *w, float *raw_q);   /* services/mvc2_gs.c: the strips' Q */
int mvc2_stage_fog(float col[4], float *nearf, float *farf) __attribute__((weak));

int gles_replay_draw(unsigned cmd, uintptr_t p, int n, volatile uint8_t *cache)
{
	if (cmd - 0x21u > 6)
		return 0;
	const typeof(RDRAW[0]) *f = &RDRAW[cmd - 0x21];
	static const uint32_t arrays[3] = { GL_VERTEX_ARRAY, GL_COLOR_ARRAY, GL_TEXTURE_COORD_ARRAY };
	const uint8_t want[3] = { 1, 1, f->tex };
	for (int i = 0; i < 3; i++) {
		if ((cache[4 * i] & 1) == want[i])
			continue;
		cache[4 * i] = want[i];
		client_state(arrays[i], want[i]);
	}
	/* WIDE in a match (evaluated before strip_q so full-screen 2D flashes/fades
	 * never receive 3D stage fog or bypass widening):
	 * 1) Full-screen 2D quads/strips (n = 4..24 covering 0..640 x 0..448: clears,
	 *    white/black flashes, fades, pause dimmers) are widened around x = 320.
	 * 2) Untextured full-height edge bands (PS2 vertical flash strips / halves)
	 *    extend their 4:3 edge vertices (x ~ 0 or 640) out to the 16:9 borders.
	 * 3) Untextured full-width tall bands (top/bottom halves of a screen flash)
	 *    are widened around x = 320.
	 * 4) Hyper Combo character flash portraits (n == 12 textured arrow strips,
	 *    constant Z >= 1000, spanning >= 440 px vertically and anchored to the
	 *    4:3 left/right edge) are shifted by -WIDE_PAD (P1) or +WIDE_PAD (P2)
	 *    so they sit flush against the 16:9 screen edges without stretching. */
	static uint8_t wide_v[24 * 24];
	int wide_handled = 0;
	if (frame_wide && gfx_widebg && G.fb && n >= 4 && n <= 24) {
		fbo_info *fb = fbo_get(G.fb);
		tex_info *ft = fb && fb->color.kind == ATT_TEX ? tex_get(fb->color.name) : NULL;
		if (ft && ft->ps2_rt) {
			float mnx = 1e9f, mxx = -1e9f, mny = 1e9f, mxy = -1e9f, mnz = 1e9f, mxz = -1e9f;
			for (int i = 0; i < n; i++) {
				const uint8_t *q = (const uint8_t *)p + i * f->stride;
				float vx, vy, vz = 0.0f;
				if (f->vtype == GL_FLOAT) {
					memcpy(&vx, q, 4);
					memcpy(&vy, q + 4, 4);
					if (f->vsize >= 3)
						memcpy(&vz, q + 8, 4);
				} else {
					int16_t sx, sy, sz = 0;
					memcpy(&sx, q, 2);
					memcpy(&sy, q + 2, 2);
					if (f->vsize >= 3)
						memcpy(&sz, q + 4, 2);
					vx = (float)sx;
					vy = (float)sy;
					vz = (float)sz;
				}
				if (vx < mnx) mnx = vx;
				if (vx > mxx) mxx = vx;
				if (vy < mny) mny = vy;
				if (vy > mxy) mxy = vy;
				if (vz < mnz) mnz = vz;
				if (vz > mxz) mxz = vz;
			}
			int flat_z = (mxz - mnz <= 1.0f);
			if (n == 12 && f->tex && flat_z && mnz >= 1000.0f && (mxy - mny) >= 440.0f) {
				float dx = 0.0f;
				if (mnx <= 40.0f && mxx < 560.0f)
					dx = -WIDE_PAD;
				else if (mxx >= 600.0f && mnx > 80.0f)
					dx = WIDE_PAD;
				if (dx != 0.0f) {
					memcpy(wide_v, (const void *)p, (size_t)n * f->stride);
					for (int i = 0; i < n; i++) {
						uint8_t *q = wide_v + i * f->stride;
						if (f->vtype == GL_FLOAT) {
							float vx;
							memcpy(&vx, q, 4);
							vx += dx;
							memcpy(q, &vx, 4);
						} else {
							int16_t sx;
							memcpy(&sx, q, 2);
							sx = (int16_t)lrintf((float)sx + dx);
							memcpy(q, &sx, 2);
						}
					}
					p = (uintptr_t)wide_v;
					wide_handled = 1;
				}
			} else if (flat_z && mnx <= 8.0f && mxx >= 632.0f &&
			           ((mny <= 16.0f && mxy >= 432.0f) || (!f->tex && (mxy - mny) >= 180.0f))) {
				memcpy(wide_v, (const void *)p, (size_t)n * f->stride);
				/* In 16:9 WIDE, Desert's left canyon cliff and Swamp's left tree edge
				 * end right at the 4:3 border, exposing Capcom's unused z=0 clear quad
				 * (0x6061e3 blue on Desert, 0x7f7f7f grey on Swamp). Replace those
				 * exact clear colors with matching horizon haze (fades/flashes untouched). */
				int stg = (n == 4 && fabsf(mnz) <= 0.5f && fabsf(mxz) <= 0.5f && mvc2_stage_id) ? mvc2_stage_id() : -1;
				int desert_bg = 0, swamp_bg = 0;
				const uint8_t *c0 = wide_v + f->coff;
				if ((stg == 1 || stg == 10) && c0[3] == 255 &&
				    c0[0] >= 80 && c0[0] <= 112 && c0[1] >= 80 && c0[1] <= 112 && c0[2] >= 210)
					desert_bg = stg;
				else if (stg == 4 && c0[3] == 255 &&
				         c0[0] >= 120 && c0[0] <= 135 && c0[1] == c0[0] && c0[2] == c0[0])
					swamp_bg = 1;
				for (int i = 0; i < n; i++) {
					uint8_t *q = wide_v + i * f->stride;
					float vy_i = 0.0f;
					if (f->vtype == GL_FLOAT) {
						float vx;
						memcpy(&vx, q, 4);
						memcpy(&vy_i, q + 4, 4);
						vx = 320.0f + (vx - 320.0f) * 1.36f;
						memcpy(q, &vx, 4);
					} else {
						int16_t sx, sy;
						memcpy(&sx, q, 2);
						memcpy(&sy, q + 2, 2);
						vy_i = (float)sy;
						sx = (int16_t)lrintf(320.0f + ((float)sx - 320.0f) * 1.36f);
						memcpy(q, &sx, 2);
					}
					if (desert_bg) {
						uint8_t *col = q + f->coff;
						int top = vy_i < 224.0f;
						if (desert_bg == 1) {
							col[0] = top ? 216 : 194;
							col[1] = top ? 108 : 132;
							col[2] = top ? 52  : 112;
						} else {
							col[0] = top ? 212 : 200;
							col[1] = top ? 154 : 168;
							col[2] = top ? 104 : 136;
						}
					} else if (swamp_bg) {
						uint8_t *col = q + f->coff;
						col[0] = 244;
						col[1] = 240;
						col[2] = 210;
					}
				}
				p = (uintptr_t)wide_v;
				wide_handled = 1;
			} else if (!f->tex && flat_z && mny <= 16.0f && mxy >= 432.0f &&
			           (mnx <= 8.0f || mxx >= 632.0f)) {
				memcpy(wide_v, (const void *)p, (size_t)n * f->stride);
				for (int i = 0; i < n; i++) {
					uint8_t *q = wide_v + i * f->stride;
					if (f->vtype == GL_FLOAT) {
						float vx;
						memcpy(&vx, q, 4);
						if (vx >= -8.0f && vx <= 8.0f)
							vx = -115.2f;
						else if (vx >= 632.0f && vx <= 648.0f)
							vx = 755.2f;
						memcpy(q, &vx, 4);
					} else {
						int16_t sx;
						memcpy(&sx, q, 2);
						if (sx >= -8 && sx <= 8)
							sx = -116;
						else if (sx >= 632 && sx <= 648)
							sx = 756;
						memcpy(q, &sx, 2);
					}
				}
				p = (uintptr_t)wide_v;
				wide_handled = 1;
			}
		}
	}
	/* A stage strip whose Q the native GS parse kept (services/mvc2_gs.c):
	 * drawn with the position (x, y, z) * w and w = Q / Q0, so that the
	 * GPU's perspective-correct interpolation gives the GS's per-pixel S / Q
	 * and T / Q instead of the quotients' straight interpolation (the
	 * stretched floors of the iOS version). Records of 36 bytes: x y z w,
	 * rgba, s0 t0, u1 v1 (unit 1 fog ramp lookup). */
	enum { PERSP_MAX = 8192 };
	static float persp_w[PERSP_MAX], persp_q[PERSP_MAX];
	static uint32_t persp[PERSP_MAX * 9];
	int strip_q = (!wide_handled && cmd == 0x27 && n <= PERSP_MAX) ? mvc2_gs_strip_w(p, n, persp_w, persp_q) : 0;
	if (strip_q) {
		const uint32_t *v = (const uint32_t *)p;
		/* Atmospheric 3D stage fog (exact linear depth curve matching xform_fog):
		 * applied via unit 1 GL_COMBINE/GL_INTERPOLATE on opaque and alpha-blended
		 * stage meshes (never far-plane skies or additive effects like auroras). */
		float fog_col[4], fog_near = 0.0f, fog_far = 0.0f;
		int fog_on = !G.unit[1].on && (!G.blend || G.blend_dst != GL_ONE) &&
		             mvc2_stage_fog && mvc2_stage_fog(fog_col, &fog_near, &fog_far);
		float inv_span = 0.0f;
		if (fog_on) {
			float span = fog_far - fog_near;
			if (span > 1.0f)
				inv_span = 1.0f / span;
			else
				fog_on = 0;
		}
		int need_sky_wide = frame_wide && gfx_widebg && mvc2_stage_id && mvc2_stage_id() == 0;
		int far_plane = 0, sky_wide = 0;
		if (need_sky_wide) {
			/* Stage 0 (Day Airship) uses narrow flat 4:3 sky cards near the GS far
			 * plane (z ~ 36..70) that need widening to fill 16:9. */
			float mnx = 1e30f, mxx = -1e30f, mny = 1e30f, mxy = -1e30f, mxz = -1e30f;
			for (int i = 0; i < n; i++) {
				float x, y, z;
				memcpy(&x, v + 6 * i + 0, 4);
				memcpy(&y, v + 6 * i + 1, 4);
				memcpy(&z, v + 6 * i + 2, 4);
				if (x < mnx) mnx = x;
				if (x > mxx) mxx = x;
				if (y < mny) mny = y;
				if (y > mxy) mxy = y;
				if (z > mxz) mxz = z;
			}
			far_plane = mxz > 0.0f && mxz <= 300.0f;
			sky_wide = far_plane && (mxx - mnx) >= 240.0f && (mxy - mny) >= 160.0f;
		} else if (fog_on) {
			/* Only check whether every vertex sits on the far plane (z <= 300);
			 * exits on vertex 0 for 99% of stage meshes (z >= 1700). */
			float mxz = -1e30f;
			for (int i = 0; i < n; i++) {
				float z;
				memcpy(&z, v + 6 * i + 2, 4);
				if (z > 300.0f) {
					mxz = z;
					break;
				}
				if (z > mxz) mxz = z;
			}
			far_plane = mxz > 0.0f && mxz <= 300.0f;
		}
		if (far_plane)
			fog_on = 0;
		if (strip_q == 2 || sky_wide || fog_on) {
			int fog_any = 0;
			int stride_w = fog_on ? 8 : 7;
			int stride_b = stride_w * 4;
			uint32_t *o = persp;
			if (fog_on) {
				const float *fv = (const float *)v;
				float *fo = (float *)o;
				for (int i = 0; i < n; i++, v += 6, fv += 6, o += 8, fo += 8) {
					float w = strip_q == 2 ? persp_w[i] : 1.0f;
					fo[0] = fv[0] * w;
					fo[1] = fv[1] * w;
					fo[2] = fv[2] * w;
					fo[3] = w;
					o[4] = v[3];
					o[5] = v[4];
					o[6] = v[5];
					float q = persp_q[i], vis;
					if (q <= fog_near)
						vis = 1.0f;
					else if (q >= fog_far)
						vis = 0.0f;
					else
						vis = (fog_far - q) * inv_span;
					if (vis < 0.996f)
						fog_any = 1;
					fo[7] = vis;
				}
				if (!fog_any && last_draw_fog && !memcmp(last_draw_fog_col, fog_col, 16))
					fog_any = 1;
			} else if (sky_wide) {
				const float *fv = (const float *)v;
				float *fo = (float *)o;
				for (int i = 0; i < n; i++, v += 6, fv += 6, o += 7, fo += 7) {
					float w = strip_q == 2 ? persp_w[i] : 1.0f;
					fo[0] = (320.0f + (fv[0] - 320.0f) * 1.20f) * w;
					fo[1] = fv[1] * w;
					fo[2] = fv[2] * w;
					fo[3] = w;
					o[4] = v[3];
					o[5] = v[4];
					o[6] = v[5];
				}
			} else {
				const float *fv = (const float *)v;
				float *fo = (float *)o;
				for (int i = 0; i < n; i++, v += 6, fv += 6, o += 7, fo += 7) {
					float w = persp_w[i];
					fo[0] = fv[0] * w;
					fo[1] = fv[1] * w;
					fo[2] = fv[2] * w;
					fo[3] = w;
					o[4] = v[3];
					o[5] = v[4];
					o[6] = v[5];
				}
			}
			if (fog_any || strip_q == 2 || sky_wide) {
				pointer(A_VERTEX, 4, GL_FLOAT, stride_b, persp);
				pointer(A_COLOR, 4, GL_UNSIGNED_BYTE, stride_b, persp + 4);
				pointer(A_TEX0 + G.client_active, 2, GL_FLOAT, stride_b, persp + 5);
				int fog_mode = fog_any ? 2 : 0;
				if (fog_mode && !G.palette && G.arr[A_VERTEX].on &&
				    whole_count(f->mode, n) > 0 && arrays_sane()) {
					int wn = whole_count(f->mode, n);
					target t;
					if (prepare(&t) && es1_bind_draw(1, 1, 1, fog_col, 0)) {
						host_abuf(0);
						glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 32, persp);
						glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 32, persp + 4);
						glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, persp + 5);
						glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, 32, persp + 7);
						glDrawArrays(f->mode, 0, wn);
					}
				} else {
					in_replay_draw = 1;
					hle_glDrawArrays(f->mode, 0, n);
					in_replay_draw = 0;
				}
				static int told;
				if (!told++)
					tlog("gles: first perspective stage strip: %d vertices, w %g..%g (fog=%d)",
					     n, persp_w[0], persp_w[n - 1], fog_mode);
				return 1;
			}
		}
	}
	pointer(A_VERTEX, f->vsize, f->vtype, f->stride, (const void *)p);
	pointer(A_COLOR, 4, GL_UNSIGNED_BYTE, f->stride, (const void *)(p + f->coff));
	if (f->tex)
		pointer(A_TEX0 + G.client_active, 2, GL_FLOAT, f->stride, (const void *)(p + f->toff));
	in_replay_draw = 1;
	hle_glDrawArrays(f->mode, 0, n);
	in_replay_draw = 0;
	return 1;
}

void hle_glDrawElements(unsigned mode, int count, unsigned type, void *indices)
{
	batch_flush();
	if (mode > GL_TRIANGLE_FAN || (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)) {
		set_error(GL_INVALID_ENUM);
		return;
	}
	if (count < 0) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	int n = whole_count(mode, count);
	if (!G.arr[A_VERTEX].on || n == 0)
		return;
	/* the indices: client memory, or an offset into the bound element buffer */
	buf_info *eb = buf_get(G.element_buffer);
	const uint8_t *src;
	if (eb) {
		uintptr_t offset = (uintptr_t)indices;
		if (!eb->data || offset + (uint64_t)n * type_bytes(type) > eb->size) {
			warn_once(WKEY(W_DRAW, 0x100 | type), "glDrawElements past element buffer end: skipped");
			return;
		}
		src = eb->data + offset;
	} else {
		if ((uintptr_t)indices < 0x10000) {   /* an offset without an element buffer (see bad_client_pointer) */
			warn_once(WKEY(W_DRAW, 0x200 | type), "glDrawElements indices 0x%x, no element buffer: skipped",
			          (unsigned)(uintptr_t)indices);
			return;
		}
		src = indices;
	}
	if (!arrays_sane())
		return;
	target t;
	if (!prepare(&t))
		return;
	sync_pointers();
	if (G.palette) {
		draw_skinned(mode, n, type, src, 0);
		return;
	}
	if (!es1_bind_arrays(0, 0, NULL))
		return;
	host_ebuf(eb ? eb->host : 0);
	glDrawElements(mode, n, type, indices);   /* an offset when an element buffer is bound */
}

/* ---- the screen and the present (gl/gles.h) ------------------------------------- */

enum { ROT_NONE, ROT_CCW, ROT_CW };

/* How the drawable is turned for the screen: a portrait drawable holds the
 * landscape picture turned 90 degrees clockwise in the game's state 1
 * (UIDevice orientation 3) and counterclockwise in state 2 (orientation 4). */
static int present_rotation(int dw, int dh)
{
	if (dw >= dh)
		return ROT_NONE;
	return UIAPP.device_orientation == 4 ? ROT_CW : ROT_CCW;
}

/* The drawable's size (the game's before it has one), its rotation and the
 * picture's rectangle on the screen: full 960x544 for WIDE (true 16:9 in
 * matches, full widescreen menus) and STRETCHED; true 4:3 (726x544 at x 117)
 * for ORIGINAL. */
static int present_geometry(float r[4], int *dw, int *dh)
{
	gfx_options_load();
	int w = G.drawable.rb && G.drawable.w > 0 ? G.drawable.w : DRAWABLE_W;
	int h = G.drawable.rb && G.drawable.h > 0 ? G.drawable.h : DRAWABLE_H;
	int rot = present_rotation(w, h);
	if (gfx_aspect != GLES_ASPECT_ORIGINAL) {
		r[0] = r[1] = 0.0f;
		r[2] = (float)SCREEN_W;
		r[3] = (float)SCREEN_H;
	} else {
		r[2] = 726.0f;   /* 544 * 4 / 3 = 725.33 -> even 726, centered at x 117 */
		r[3] = (float)SCREEN_H;
		r[0] = ((float)SCREEN_W - r[2]) / 2.0f;
		r[1] = 0.0f;
	}
	if (dw)
		*dw = w;
	if (dh)
		*dh = h;
	return rot;
}

void gles_picture_rect(float r[4]) { present_geometry(r, NULL, NULL); }

/* picture coordinates (a, b in 0..1, left to right and top to bottom) to the
 * drawable's (u, v), top-left origin as the iPhone shows it */
static void picture_to_drawable(int rot, float a, float b, float *u, float *v)
{
	switch (rot) {
	case ROT_CCW: *u = 1.0f - b; *v = a; break;   /* state 1: picture (x, y) is drawable (320 - y, x) */
	case ROT_CW: *u = b; *v = 1.0f - a; break;
	default: *u = a; *v = b; break;
	}
}

int gles_screen_to_drawable(float px, float py, float *u, float *v)
{
	float r[4];
	int rot = present_geometry(r, NULL, NULL);
	float a = (px - r[0]) / r[2], b = (py - r[1]) / r[3];
	int inside = a >= 0.0f && a < 1.0f && b >= 0.0f && b < 1.0f;
	picture_to_drawable(rot, clamp01(a), clamp01(b), u, v);
	return inside;
}

/* The offscreen screen image for a w x h drawable: a VitaRender framebuffer on an
 * RGBA texture sized to the Vita's 960x544 display (rotated 544x960 for a
 * portrait drawable), so present_display draws 1:1 pixels without a second
 * horizontal resample. */
static void screen_setup(int w, int h)
{
	gfx_options_load();
	int rot = w < h;
	int tw = rot ? SCREEN_H : SCREEN_W, th = rot ? SCREEN_W : SCREEN_H;
	float s = (float)SCREEN_H / (float)(rot ? w : h);
	if (G.screen.fb && G.screen.w == tw && G.screen.h == th) {
		G.screen.scale = s;
		return;
	}
	if (G.screen.fb) {
		GLuint fb = G.screen.fb, tex = G.screen.tex, dr = G.screen.depth_rbo;
		glDeleteFramebuffers(1, &fb);
		glDeleteTextures(1, &tex);
		if (dr)
			glDeleteRenderbuffers(1, &dr);
		if (H.fb == G.screen.fb)
			H.fb = UNKNOWN;
		for (int u = 0; u < MAX_UNITS; u++)
			if (H.bound[u] == G.screen.tex)
				H.bound[u] = UNKNOWN;
		memset(&G.screen, 0, sizeof(G.screen));
	}
	GLuint tex = 0, fb = 0, dr = 0;
	glGenTextures(1, &tex);
	if (!tex) {
		warn_once(WKEY(W_SCREEN, 1), "screen image: no VitaRender texture");
		return;
	}
	host_bind(0, tex);
	GLint flt = gfx_sharp ? GL_NEAREST : GL_LINEAR;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, flt);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, flt);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	uint32_t *black = malloc((size_t)tw * th * 4);
	if (black)
		for (size_t i = 0, n = (size_t)tw * th; i < n; i++)
			black[i] = 0xff000000u;
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, black);
	free(black);
	glGenFramebuffers(1, &fb);
	if (!fb) {
		glDeleteTextures(1, &tex);
		H.bound[0] = UNKNOWN;
		warn_once(WKEY(W_SCREEN, 2), "screen image: no VitaRender framebuffer");
		return;
	}
	host_fb(fb);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
	glGenRenderbuffers(1, &dr);
	if (dr) {
		glBindRenderbuffer(GL_RENDERBUFFER, dr);
		glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, tw, th);
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, dr);
	}
	G.screen.tex = tex;
	G.screen.fb = fb;
	G.screen.depth_rbo = dr;
	G.screen.w = tw;
	G.screen.h = th;
	G.screen.scale = s;
	tlog("gles: screen image %dx%d (native 1:1, filter %s)", tw, th, gfx_sharp ? "sharp" : "smooth");
}

/* A quad on the display (screen pixels, top-left origin) with texture
 * coordinates tc (NULL: untextured) in gray level c. */
static void display_quad(const float r[4], const float *tc, float c)
{
	static const float DISPLAY_ORTHO[16] = {
		2.0f / SCREEN_W, 0.0f, 0.0f, 0.0f,
		0.0f, -2.0f / SCREEN_H, 0.0f, 0.0f,
		0.0f, 0.0f, 1.0f, 0.0f,
		-1.0f, 1.0f, 0.0f, 1.0f,
	};
	const float v[8] = { r[0], r[1], r[0] + r[2], r[1], r[0], r[1] + r[3], r[0] + r[2], r[1] + r[3] };
	host_abuf(0);
	vrenFfpSetMvpMatrix(DISPLAY_ORTHO);
	vrenFfpSetTexMatrix0(NULL);
	vrenFfpTexEnvMode(0, GL_MODULATE);
	vrenFfpColor4f(c, c, c, 1.0f);
	vrenFfpSetAlphaTest(false);
	H.ffp_mvp_gen = 0;
	H.ffp_tex_gen = 0;
	if (!vrenFfpPrepareBind(false, tc != NULL, false, false, NULL))
		return;
	H.attr_mask = tc ? (1u | 4u) : 1u;
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, v);
	if (tc)
		glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, tc);
	H.tex_on[0] = tc != NULL;
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* uikit/alert.c (weak: absent until it is linked) */
void alert_overlay_draw(void) __attribute__((weak));
int alert_overlay_active(void) __attribute__((weak));
void lobby_overlay_draw(void) __attribute__((weak));   /* services/mvc2_lobby.c */

static void present_display(void);

/* -presentRenderbuffer: present the frame as drawn */
void gles_present(void)
{
	batch_flush();
	present_display();
}

uint32_t gles_frames_presented(void)
{
	return G.frames;
}

static void present_display(void)
{
	/* The screen image on the display, upright and aspect-correct between
	 * black bars, then the alert box over it with the overlay's own state;
	 * ours is sent again afterwards. */
	host_neutral();
	host_fb(0);
	glViewport(0, 0, SCREEN_W, SCREEN_H);
	H.vp_ok = 0;
	static const float all[4] = { 0.0f, 0.0f, SCREEN_W, SCREEN_H };
	display_quad(all, NULL, 0.0f);
	if (G.screen.fb) {
		float r[4], tc[8];
		int rot = present_geometry(r, NULL, NULL);
		if (r[0] > 0.5f && gfx_borders && mvc2_border_draw) {
			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			mvc2_border_draw(r[0], r[2]);
			host_neutral();
			H.bound[0] = UNKNOWN;
		}
		/* corners top-left, top-right, bottom-left, bottom-right of the picture;
		 * the texture's t runs from the bottom (GL's rows);
		 * scale UVs to the subrect actually rendered into G.screen (1:1 pixels) */
		float ux = (rot ? r[3] : r[2]) / (float)G.screen.w;
		float uy = (rot ? r[2] : r[3]) / (float)G.screen.h;
		static const float corner[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
		for (int i = 0; i < 4; i++) {
			float u, v;
			picture_to_drawable(rot, corner[2 * i], corner[2 * i + 1], &u, &v);
			tc[2 * i] = u * ux;
			tc[2 * i + 1] = (1.0f - v) * uy;
		}
		host_bind(0, G.screen.tex);
		display_quad(r, tc, 1.0f);
	}
	frame_wide = gles_wide_active();
	if (lobby_overlay_draw)
		lobby_overlay_draw();
	if (alert_overlay_draw && (!alert_overlay_active || alert_overlay_active()))
		alert_overlay_draw();
	HLE_BLOCKING(vrenSwapBuffersEx(true, false));
	host_resync();
	uikit_frame_presented = 1;
	if (G.frames++ == 0)
		tlog("gles: first frame presented");
}

/* ---- EAGL (gl/gles.h) ----------------------------------------------------------- */

int gles_bind_drawable(uint32_t rb, int w, int h, int rgba8)
{
	batch_flush();
	if (!rb)
		rb = G.rb;
	rbo_info *r = rb ? rbo_make(rb) : NULL;
	if (!r) {
		warn_once(WKEY(W_DRAWABLE, 0), "renderbufferStorage:fromDrawable: no renderbuffer");
		return 0;
	}
	r->w = w;
	r->h = h;
	r->storage = 1;
	r->fmt = rgba8 ? GL_RGBA8 : GL_RGB565;
	int same = G.drawable.w == w && G.drawable.h == h && G.drawable.fmt == r->fmt;
	G.drawable.rb = rb;
	G.drawable.w = w;
	G.drawable.h = h;
	G.drawable.fmt = r->fmt;
	if (!G.vp_set) {
		G.vp[0] = G.vp[1] = 0;
		G.vp[2] = w;
		G.vp[3] = h;
	}
	if (!G.scissor_set) {
		G.scissor_box[0] = G.scissor_box[1] = 0;
		G.scissor_box[2] = w;
		G.scissor_box[3] = h;
	}
	screen_setup(w, h);
	if (!same)
		tlog("gles: drawable %dx%d %s renderbuffer %u, %s, display %dx%d", w, h,
		     rgba8 ? "RGBA8" : "RGB565", (unsigned)rb, w < h ? "rotated" : "unrotated", SCREEN_W, SCREEN_H);
	return 1;
}

uint32_t gles_bound_renderbuffer(void) { return G.rb; }

void gles_context_made(void)
{
	batch_flush();
	host_resync();
	batch_setup();
}

/* ---- setup (I line): GL's initial state ---------------------------------------- */

void gles_init(void)
{
	G.blend_src = GL_ONE;
	G.blend_dst = GL_ZERO;
	G.alpha_func = GL_ALWAYS;
	G.depth_func = GL_LESS;
	G.depth_mask = 1;
	G.clear_depth = 1.0f;
	G.cull_mode = GL_BACK;
	G.front_face = GL_CCW;
	G.shade_model = GL_SMOOTH;
	for (int i = 0; i < 4; i++) {
		G.cmask[i] = 1;
		G.color[i] = 1.0f;
	}
	for (int i = 0; i < 5; i++)
		G.hint[i] = GL_DONT_CARE;
	G.unpack_align = G.pack_align = 4;
	for (int i = 0; i < N_TRACKED; i++)
		G.caps[i] = TRACKED_CAPS[i] == GL_DITHER || TRACKED_CAPS[i] == GL_MULTISAMPLE;   /* on by default */
	for (int i = 0; i < MAX_LIGHTS; i++) {
		G.spot_dir[i][2] = -1.0f;
		G.spot_cutoff[i] = 180.0f;
	}
	for (int u = 0; u < MAX_UNITS; u++)
		G.unit[u].env_mode = GL_MODULATE;
	for (int k = 0; k < N_ARRAYS; k++) {
		G.arr[k].size = 4;
		G.arr[k].type = GL_FLOAT;
	}
	G.arr[A_NORMAL].size = 3;
	G.arr[A_WEIGHT].size = G.arr[A_MATRIX].size = 0;
	G.arr[A_MATRIX].type = GL_UNSIGNED_BYTE;
	G.mode = GL_MODELVIEW;
	stack_init(&G.mv, MV_DEPTH, GL_MODELVIEW, 0);
	stack_init(&G.proj, PROJ_DEPTH, GL_PROJECTION, 0);
	for (int u = 0; u < MAX_UNITS; u++)
		stack_init(&G.tex[u], TEX_DEPTH, GL_TEXTURE, u);
	for (int j = 0; j < MAX_PALETTE; j++)
		mat_identity(G.pal[j]);
	H.fb = UNKNOWN;
	H.adjust_on = H.mask = H.depth_on = H.unit = H.cunit = -1;
	H.abuf = H.ebuf = UNKNOWN;
	H.attr_mask = 0;
	H.mvp_gen = 1;
	H.tex_gen = 1;
	H.ffp_mvp_gen = 0;
	H.ffp_tex_gen = 0;
	H.cached_mvp_gen = 0;
	for (int u = 0; u < MAX_UNITS; u++) {
		H.bound[u] = UNKNOWN;
		H.tex_on[u] = -1;
	}
}

/* ---- MarvelCap2Us ---------------------------------------------------------------- */

/* the depth glClear writes (clear_quad): kept here, as every other GL state */
void hle_glClearDepthf(float d) { G.clear_depth = clamp01(d); }

/* through this file's matrix stacks, as glMultMatrixf (VitaRender's own glOrthof
 * would change a matrix the next draw overwrites) */
void hle_glOrthof(float l, float r, float b, float t, float n, float f)
{
	if (l == r || b == t || n == f) {
		set_error(GL_INVALID_VALUE);
		return;
	}
	/* Pass 1 (the 1024x512 PS2 scene FBO): in WIDE mode during a match, map
	 * PS2 X [-WIDE_PAD, 640 + WIDE_PAD] onto FBO [0, 640] (0..0.625 of 1024),
	 * keeping fighters and HUD at exact 4:3 proportions while revealing the
	 * 3D stage out to both edges of the 960x544 display. */
	if (l == 0.0f && r == 1024.0f && ((b == 0.0f && t == 512.0f) || (b == 512.0f && t == 0.0f))) {
		frame_wide = gles_wide_active();
		if (frame_wide) {
			l = -WIDE_PAD;
			r = -WIDE_PAD + (640.0f + 2.0f * WIDE_PAD) * (1024.0f / 640.0f);
		}
	}
	float o[16];
	mat_identity(o);
	o[0] = 2.0f / (r - l);
	o[5] = 2.0f / (t - b);
	o[10] = -2.0f / (f - n);
	o[12] = -(r + l) / (r - l);
	o[13] = -(t + b) / (t - b);
	o[14] = -(f + n) / (f - n);
	float *a = cur_matrix();
	mat_mul(a, a, o);
	matrix_changed();
}
void hle_glTexEnvi(unsigned int target, unsigned int pname, int param) { hle_glTexEnvf(target, pname, (float)param); }
