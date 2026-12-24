/* Pre-launch Setup Menu rendered with game artwork and fonts. */
#include <psp2/ctrl.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "gfx.h"
#include "input.h"
#include "log.h"
#include "services.h"

#define STBI_NO_STDIO
#include "stb_image.h"   /* compiled in platform/gfx.c */

#include "mvc2_setup_fonts.h"

#define PI 3.14159265f

/* ---- the game's pictures ----------------------------------------------------- */

typedef struct {
	uint8_t *px;   /* RGBA, straight alpha */
	int w, h;
} image;

static uint8_t *read_file(const char *path, uint32_t *size)
{
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0)
		return NULL;
	SceOff n = sceIoLseek(fd, 0, SCE_SEEK_END);
	sceIoLseek(fd, 0, SCE_SEEK_SET);
	uint8_t *buf = n > 0 && n < (16 << 20) ? malloc((size_t)n) : NULL;
	int got = buf ? sceIoRead(fd, buf, (SceSize)n) : -1;
	sceIoClose(fd);
	if (got != (int)n) {
		free(buf);
		return NULL;
	}
	*size = (uint32_t)n;
	return buf;
}

static uint32_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* The first picture of the TIM2 file at d (n bytes): 8-bit or 4-bit indexed
 * with a 32-bit palette, or 32-bit direct. PS2 alpha: 0x80 is opaque. */
static int tim2_decode(const uint8_t *d, uint32_t n, image *out)
{
	if (n < 0x40 || memcmp(d, "TIM2", 4))
		return -1;
	const uint8_t *p = d + (d[5] ? 0x80 : 0x10);   /* format 1 aligns the pictures to 128 bytes */
	if (p + 0x30 > d + n)
		return -1;
	uint32_t clut_size = rd32(p + 4), img_size = rd32(p + 8), hsz = rd16(p + 12), ncol = rd16(p + 14);
	unsigned ctype = p[0x12], itype = p[0x13];
	int w = (int)rd16(p + 0x14), h = (int)rd16(p + 0x16);
	uint32_t avail = n - (uint32_t)(p - d);   /* sizes against the bytes left: no pointer can wrap */
	if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || hsz < 0x30 || hsz > avail || img_size > avail - hsz
	    || clut_size > avail - hsz - img_size)
		return -1;
	const uint8_t *pix = p + hsz, *clut = pix + img_size;
	uint8_t pal[256][4];
	if (itype == 4 || itype == 5) {
		if ((ctype & 0x3f) != 3 || ncol * 4 > clut_size || ncol > 256)
			return -1;
		for (unsigned i = 0; i < 256; i++) {
			unsigned j = i;
			if (itype == 5 && !(ctype & 0x80))   /* CSM1: entries 8-15 and 16-23 of every 32 swapped */
				j = (i & ~0x18u) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
			if (j < ncol) {
				memcpy(pal[i], clut + j * 4, 4);
				pal[i][3] = pal[i][3] >= 0x80 ? 255 : pal[i][3] * 2;
			} else
				memset(pal[i], 0, 4);
		}
	}
	uint32_t need = itype == 5 ? (uint32_t)(w * h) : itype == 4 ? (uint32_t)(w * h + 1) / 2 : itype == 3 ? (uint32_t)(w * h * 4) : 0;
	if (!need || img_size < need)
		return -1;
	uint8_t *px = malloc((size_t)w * h * 4);
	if (!px)
		return -1;
	for (int i = 0; i < w * h; i++) {
		uint8_t *o = px + i * 4;
		if (itype == 5)
			memcpy(o, pal[pix[i]], 4);
		else if (itype == 4)
			memcpy(o, pal[(pix[i >> 1] >> ((i & 1) * 4)) & 15], 4);
		else {
			memcpy(o, pix + i * 4, 4);
			o[3] = o[3] >= 0x80 ? 255 : o[3] * 2;
		}
	}
	out->px = px;
	out->w = w;
	out->h = h;
	return 0;
}

/* entry `index` of a TEX container (DM??TEX.BIN) */
static int tex_entry(const uint8_t *d, uint32_t n, int index, image *out)
{
	for (int i = 0; (uint32_t)(i + 1) * 16 <= n; i++) {
		const uint8_t *e = d + i * 16;
		if ((int16_t)rd16(e) <= 0)
			return -1;
		if (i == index) {
			uint32_t off = rd32(e + 8);
			return off < n ? tim2_decode(d + off, n - off, out) : -1;
		}
	}
	return -1;
}

static int png_decode(const uint8_t *d, uint32_t n, image *out)
{
	int w, h, c;
	uint8_t *px = stbi_load_from_memory(d, (int)n, &w, &h, &c, 4);
	if (!px)
		return -1;
	out->px = px;   /* stbi's malloc: free() releases it */
	out->w = w;
	out->h = h;
	return 0;
}

static int load_png(const char *path, image *out)
{
	uint32_t n;
	uint8_t *d = read_file(path, &n);
	int r = d ? png_decode(d, n, out) : -1;
	free(d);
	return r;
}

static texture *upload_crop(const image *im, int x, int y, int w, int h)
{
	if (!im->px || x < 0 || y < 0 || x + w > im->w || y + h > im->h)
		return NULL;
	uint8_t *px = malloc((size_t)w * h * 4);
	if (!px)
		return NULL;
	for (int r = 0; r < h; r++)
		memcpy(px + r * w * 4, im->px + ((y + r) * im->w + x) * 4, w * 4);
	texture *t = gfx_texture_from_rgba(px, w, h);
	free(px);
	return t;
}

static void image_free(image *im)
{
	free(im->px);
	im->px = NULL;
}

/* ---- text -------------------------------------------------------------------- */

enum { FONT_L, FONT_D, FONT_I, NFONTS };   /* labels, descriptions, instructions */

typedef struct {
	const mfont_glyph *g;
	int n, track, space, h;
	const image *src[2];
	int upper;       /* small letters drawn as capitals */
	int neighbours;  /* darken a neighbouring letter's fill caught in a glyph's rectangle */
} font_def;

static image font_src[4];   /* DM15TEX 1, DM0CTEX 6, MEMORYFONT, padmvsc2 */
static font_def fonts[NFONTS];

#define TEXT_PAD 4
#define NTEXTS 160

typedef struct {
	char key[96];
	int font;
	texture *t;
	int w, h;   /* the texture's; the text is w - 2 * TEXT_PAD wide */
} text_entry;

static text_entry texts[NTEXTS];
static int ntexts;

static const mfont_glyph *glyph_of(const font_def *f, unsigned c)
{
	if (f->upper && c >= 'a' && c <= 'z')
		c -= 32;
	for (int k = 0; k < 2; k++) {
		for (int i = 0; i < f->n; i++)
			if (f->g[i].ch == c)
				return &f->g[i];
		if (c != '"')
			break;
		c = 0x93;   /* the description font has only curly quotes */
	}
	return NULL;
}

static void texts_free(void)
{
	for (int i = 0; i < ntexts; i++)
		gfx_free_texture(texts[i].t);
	ntexts = 0;
}

static text_entry *text_get(int font, const char *s)
{
	for (int i = 0; i < ntexts; i++)
		if (texts[i].font == font && !strcmp(texts[i].key, s))
			return &texts[i];
	if (ntexts == NTEXTS)
		texts_free();
	const font_def *f = &fonts[font];
	int pen = TEXT_PAD, right = 0;
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		const mfont_glyph *g = *p == ' ' ? NULL : glyph_of(f, *p);
		if (!g) {
			pen += f->space;
			continue;
		}
		if (pen - g->lsb + g->w > right)
			right = pen - g->lsb + g->w;
		pen += g->fw + f->track;
	}
	int w = (right > pen ? right : pen) + TEXT_PAD, h = f->h;
	uint8_t *buf = calloc((size_t)w * h, 4);
	if (!buf)
		return NULL;
	pen = TEXT_PAD;
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		const mfont_glyph *g = *p == ' ' ? NULL : glyph_of(f, *p);
		if (!g) {
			pen += f->space;
			continue;
		}
		const image *src = f->src[g->src];
		int left = pen - g->lsb;
		for (int y = 0; y < g->h && y < h; y++)
			for (int x = 0; x < g->w; x++) {
				int sx = g->x + x, sy = g->y + y;
				if (sx >= src->w || sy >= src->h || left + x < 0 || left + x >= w)
					continue;
				const uint8_t *q = src->px + (sy * src->w + sx) * 4;
				unsigned r = q[0], gr = q[1], b = q[2], a = q[3];
				if (f->neighbours && (x < g->lsb || x >= g->lsb + g->fw) && r + gr > 200) {
					r = r < 24 ? r : 24;
					gr = gr < 20 ? gr : 20;
					b = b < 6 ? b : 6;
				}
				uint8_t pm[4] = { (uint8_t)(r * a / 255), (uint8_t)(gr * a / 255), (uint8_t)(b * a / 255), (uint8_t)a };
				uint8_t *o = buf + (y * w + left + x) * 4;
				for (int c = 0; c < 4; c++)
					if (pm[c] > o[c])
						o[c] = pm[c];
			}
		pen += g->fw + f->track;
	}
	for (int i = 0; i < w * h; i++) {   /* back to straight alpha, for the usual blending */
		uint8_t *o = buf + i * 4;
		for (int c = 0; o[3] && c < 3; c++) {
			unsigned v = o[c] * 255u / o[3];
			o[c] = v > 255 ? 255 : (uint8_t)v;
		}
	}
	text_entry *e = &texts[ntexts];
	snprintf(e->key, sizeof(e->key), "%s", s);
	e->font = font;
	e->t = gfx_texture_from_rgba(buf, w, h);
	e->w = w;
	e->h = h;
	free(buf);
	if (!e->t)
		return NULL;
	ntexts++;
	return e;
}

/* ---- drawing, in screen pixels (gfx_begin's projection) ------------------------ */

/* one vertex's colour, 0xRRGGBBAA */
static void rgba1(uint8_t *c, uint32_t v)
{
	c[0] = v >> 24;
	c[1] = v >> 16;
	c[2] = v >> 8;
	c[3] = v;
}

/* four vertices' colours */
static void rgba4(uint8_t *c, uint32_t a, uint32_t b, uint32_t d, uint32_t e)
{
	rgba1(c, a);
	rgba1(c + 4, b);
	rgba1(c + 8, d);
	rgba1(c + 12, e);
}

static void draw_verts(GLenum mode, const texture *t, const float *xy, const float *uv, const uint8_t *rgba, int n)
{
	gfx_draw_2d(mode, t ? t->id : 0, xy, uv, rgba, n);
}

/* a rectangle of a texture (texture pixels) drawn at x, y, w, h; colours at
 * the top and the bottom */
static void sprite(const texture *t, float sx, float sy, float sw, float sh, float x, float y, float w, float h, uint32_t top,
                   uint32_t bottom)
{
	if (!t)
		return;
	float u0 = sx / t->w, v0 = sy / t->h, u1 = (sx + sw) / t->w, v1 = (sy + sh) / t->h;
	const float xy[8] = { x, y, x + w, y, x, y + h, x + w, y + h };
	const float uv[8] = { u0, v0, u1, v0, u0, v1, u1, v1 };
	uint8_t c[16];
	rgba4(c, top, top, bottom, bottom);
	draw_verts(GL_TRIANGLE_STRIP, t, xy, uv, c, 4);
}

static void rect(float x, float y, float w, float h, uint32_t color)
{
	const float xy[8] = { x, y, x + w, y, x, y + h, x + w, y + h };
	uint8_t c[16];
	rgba4(c, color, color, color, color);
	draw_verts(GL_TRIANGLE_STRIP, NULL, xy, NULL, c, 4);
}

static void frame(float x, float y, float w, float h, float t, uint32_t color)
{
	rect(x, y, w, t, color);
	rect(x, y + h - t, w, t, color);
	rect(x, y + t, t, h - 2 * t, color);
	rect(x + w - t, y + t, t, h - 2 * t, color);
}

static void line(float x0, float y0, float x1, float y1, float width, uint32_t color)
{
	float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
	if (l < 1)
		return;
	float nx = -dy / l * width / 2, ny = dx / l * width / 2;
	const float xy[8] = { x0 + nx, y0 + ny, x1 + nx, y1 + ny, x0 - nx, y0 - ny, x1 - nx, y1 - ny };
	uint8_t c[16];
	rgba4(c, color, color, color, color);
	draw_verts(GL_TRIANGLE_STRIP, NULL, xy, NULL, c, 4);
}

static void triangle(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t color)
{
	const float xy[6] = { x0, y0, x1, y1, x2, y2 };
	uint8_t c[16];
	rgba4(c, color, color, color, color);
	draw_verts(GL_TRIANGLES, NULL, xy, NULL, c, 3);
}

enum { LEFT, CENTER, RIGHT };

/* the width of s drawn at scale */
static float text_width(int font, const char *s, float scale)
{
	text_entry *e = text_get(font, s);
	return e ? (e->w - 2 * TEXT_PAD) * scale : 0;
}

/* s with its box's top at y; x is its left edge, centre or right edge */
static float text(int font, const char *s, float x, float y, float scale, uint32_t top, uint32_t bottom, int align)
{
	text_entry *e = text_get(font, s);
	if (!e)
		return 0;
	float w = (e->w - 2 * TEXT_PAD) * scale;
	if (align == CENTER)
		x -= w / 2;
	else if (align == RIGHT)
		x -= w;
	sprite(e->t, 0, 0, e->w, e->h, x - TEXT_PAD * scale, y, e->w * scale, e->h * scale, top, bottom);
	return w;
}

/* s centred on cx, cy, turned by `angle` radians */
static void text_turned(int font, const char *s, float cx, float cy, float scale, uint32_t color, float angle)
{
	text_entry *e = text_get(font, s);
	if (!e)
		return;
	float hw = e->w * scale / 2, hh = e->h * scale / 2, c = cosf(angle), sn = sinf(angle);
	const float lx[4] = { -hw, hw, -hw, hw }, ly[4] = { -hh, -hh, hh, hh };
	float xy[8];
	for (int i = 0; i < 4; i++) {
		xy[i * 2] = cx + lx[i] * c - ly[i] * sn;
		xy[i * 2 + 1] = cy + lx[i] * sn + ly[i] * c;
	}
	const float uv[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
	uint8_t col[16];
	rgba4(col, color, color, color, color);
	draw_verts(GL_TRIANGLE_STRIP, e->t, xy, uv, col, 4);
}

/* ---- the screen's pieces ------------------------------------------------------- */

static texture *t_marble, *t_pills, *t_plate, *t_symbols, *t_box, *t_check, *t_vita;

/* DM0CTEX entry 14 */
#define PILL_SLATE 100, 64, 98, 40
#define PILL_OUTLINE 0, 64, 100, 40
#define PILL_LIME 0, 184, 244, 36

/* a pill of the texture's rectangle, its round ends kept round */
static void pill_piece(float sx, float sy, float sw, float sh, float x, float y, float w, float h, uint32_t color)
{
	float cs = sh / 2, cd = h / 2;
	if (cd * 2 > w)
		cd = w / 2;
	sprite(t_pills, sx, sy, cs, sh, x, y, cd, h, color, color);
	sprite(t_pills, sx + cs, sy, sw - 2 * cs, sh, x + cd, y, w - 2 * cd, h, color, color);
	sprite(t_pills, sx + sw - cs, sy, cs, sh, x + w - cd, y, cd, h, color, color);
}

static int frame_no;

static void pill(float x, float y, float w, float h, int lit)
{
	if (lit) {
		unsigned v = 232 + (unsigned)(23 * (0.5f + 0.5f * sinf(frame_no * 0.08f)));   /* a slow glow */
		pill_piece(PILL_LIME, x, y + h * 0.04f, w, h * 0.92f, v << 24 | v << 16 | v << 8 | 0xff);
	} else
		pill_piece(PILL_SLATE, x, y, w, h, 0xffffffff);
	pill_piece(PILL_OUTLINE, x, y, w, h, 0xffffffff);
}

/* the TRAINING MENU's background: the marble tile 3x2 over dark blue, the
 * tiles' inner corners light and the screen's edges dark */
static void background(void)
{
	rect(0, 0, SCREEN_W, SCREEN_H, 0x000066ffu);
	if (!t_marble)
		return;
	static const float k[3][4] = { { 0.10f, 0.15f, 0.15f, 0.05f }, { 0.20f, 0.88f, 0.88f, 0.20f }, { 0.05f, 0.15f, 0.15f, 0.08f } };
	const float tw = SCREEN_W / 3.0f, th = SCREEN_H / 2.0f;
	for (int r = 0; r < 2; r++)
		for (int c = 0; c < 3; c++) {
			const float xy[8] = { c * tw, r * th, (c + 1) * tw, r * th, c * tw, (r + 1) * th, (c + 1) * tw, (r + 1) * th };
			const float uv[8] = { 0, 0, 1, 0, 0, 1, 1, 1 };
			const float a[4] = { k[r][c], k[r][c + 1], k[r + 1][c], k[r + 1][c + 1] };
			uint8_t col[16];
			for (int i = 0; i < 4; i++) {
				col[i * 4 + 0] = col[i * 4 + 1] = col[i * 4 + 2] = 255;
				col[i * 4 + 3] = (uint8_t)(a[i] * 255);
			}
			draw_verts(GL_TRIANGLE_STRIP, t_marble, xy, uv, col, 4);
		}
}

/* the oval title badge: a chrome rim, the brushed-metal plate and two
 * yellow words, tilted as the game's */
static void badge(const char *l1, const char *l2)
{
	enum { SEG = 48 };
	const float cx = 150, cy = 92, rx = 118, ry = 68, tilt = -0.10f;
	const float ct = cosf(tilt), st = sinf(tilt);
	float xy[SEG * 6 * 2], uv[SEG * 6 * 2];
	uint8_t col[SEG * 6 * 4];
	/* the shadow and the rim: bands between ellipses, dark-light-dark */
	static const struct { float r0, r1; uint32_t c0, c1; } bands[] = {
		{ 12, 10, 0x00000000u, 0x00000070u },   /* soft shadow */
		{ 10, 6, 0x505a90ffu, 0xe8ecffffu },
		{ 6, 2, 0xe8ecffffu, 0x8890c0ffu },
		{ 2, 0, 0x30365cffu, 0x30365cffu },
	};
	for (unsigned b = 0; b < sizeof(bands) / sizeof(bands[0]); b++) {
		int n = 0;
		for (int i = 0; i < SEG; i++) {
			for (int k = 0; k < 6; k++) {
				static const int seg[6] = { 0, 1, 0, 1, 1, 0 }, out[6] = { 1, 1, 0, 1, 0, 0 };
				float a = (i + seg[k]) * 2 * PI / SEG, r = out[k] ? bands[b].r0 : bands[b].r1;
				float lx = cosf(a) * (rx + r), ly = sinf(a) * (ry + r);
				xy[n * 2] = cx + lx * ct - ly * st + (b == 0 ? 4 : 0);
				xy[n * 2 + 1] = cy + lx * st + ly * ct + (b == 0 ? 5 : 0);
				rgba1(col + n * 4, out[k] ? bands[b].c0 : bands[b].c1);
				n++;
			}
		}
		draw_verts(GL_TRIANGLES, NULL, xy, NULL, col, n);
	}
	/* the plate: DM0CTEX entry 16's brushed metal, inside its octagon's border */
	const float sx = 40, sy = 20, sw = 176, sh = 100;
	int n = 0;
	for (int i = 0; i < SEG; i++) {
		const float a0 = i * 2 * PI / SEG, a1 = (i + 1) * 2 * PI / SEG;
		const float lx[3] = { 0, cosf(a0) * rx, cosf(a1) * rx }, ly[3] = { 0, sinf(a0) * ry, sinf(a1) * ry };
		for (int k = 0; k < 3; k++) {
			xy[n * 2] = cx + lx[k] * ct - ly[k] * st;
			xy[n * 2 + 1] = cy + lx[k] * st + ly[k] * ct;
			uv[n * 2] = t_plate ? (sx + (lx[k] / rx + 1) / 2 * sw) / t_plate->w : 0;
			uv[n * 2 + 1] = t_plate ? (sy + (ly[k] / ry + 1) / 2 * sh) / t_plate->h : 0;
			rgba1(col + n * 4, t_plate ? 0xf0f0ffffu : 0xb8bcd8ffu);
			n++;
		}
	}
	draw_verts(GL_TRIANGLES, t_plate, xy, uv, col, n);
	const float ta = -0.24f, tc = cosf(ta), ts = sinf(ta);
	const float sc = l2 ? 1.45f : 1.6f, dy = l2 ? 17 : 0;
	text_turned(FONT_L, l1, cx - dy * -ts - 4, cy - dy * tc, sc, 0xffff00ff, ta);
	if (l2)
		text_turned(FONT_L, l2, cx + dy * -ts + 4, cy + dy * tc, sc, 0xffff00ff, ta);
}

static void instruction(const char *s)
{
	text(FONT_I, s, 944, 16, 1.7f, 0xffffffff, 0xffffffff, RIGHT);
}

static void panel(float x, float y, float w, float h)
{
	rect(x, y, w, h, 0x0a1250d0u);
	frame(x, y, w, h, 2, 0x7896ffffu);
}

static void arrow(float x, float cy, int dir, uint32_t color)
{
	const float s = 9;
	triangle(x + dir * s * 1.25f, cy, x - dir * s, cy - s * 1.25f, x - dir * s, cy + s * 1.25f, 0x000000c0u);
	triangle(x + dir * s, cy, x - dir * (s - 2), cy - s, x - dir * (s - 2), cy + s, color);
}

/* ---- the options ------------------------------------------------------------------ */

typedef struct {
	const char *label;
	const char *key;        /* conf.ini's; NULL: the showpad file */
	int n;
	const char *shown[5], *conf[5];
	const char *desc[5][2];
	uint32_t top, bottom;   /* the label's colours */
} option;

enum { OPT_FPS, OPT_SPEED, OPT_SCREEN, OPT_BORDERS, OPT_IMAGE, OPT_PAD, OPT_UNLOCK, NOPTS };

static const option opts[NOPTS] = {
	{ "FRAME RATE", "60fps", 2, { "60 FPS", "20 FPS" }, { "1", "0" },
	  { { "The game draws 60 frames a second, as smooth as the arcade.", "Recommended." },
	    { "20 frames a second, as in the iOS version.", "The game runs at the same speed." } },
	  0xbef0ffffu, 0x46aaffffu },
	{ "GAME SPEED", "gamespeed", 5, { "IOS", "NORMAL", "TURBO", "TURBO 2", "FREE" },
	  { "ios", "normal", "turbo1", "turbo2", "free" },
	  { { "The iOS version's speed: one game step for every frame.", "Recommended." },
	    { "The arcade's NORMAL speed: 17 percent faster than iOS.", NULL },
	    { "The arcade's TURBO speed: 25 percent faster than iOS.", NULL },
	    { "The arcade's TURBO 2 speed: 50 percent faster than iOS.", NULL },
	    { "The game's own GAME SPEED option and the players' choice", "at the character select decide." } },
	  0xaac8ffffu, 0x506effffu },
	{ "SCREEN SIZE", "screen", 3, { "WIDE", "STRETCHED", "ORIGINAL" }, { "wide", "stretched", "original" },
	  { { "True 16:9 in matches: 3D stages fill the screen, fighters stay 4:3.", "Game menus fill the widescreen display too." },
	    { "The picture is stretched across the whole PS Vita screen.", NULL },
	    { "The arcade's 4:3 picture in the middle of the screen.", NULL } },
	  0xfffa8cffu, 0xffbe1effu },
	{ "BORDERS", "borders", 2, { "ON", "OFF" }, { "marble", "off" },
	  { { "Shows game borders instead of black bars", "in ORIGINAL 4:3 mode." },
	    { "Plain black bars at the sides in ORIGINAL 4:3 mode.", NULL } },
	  0x96f0c8ffu, 0x28b478ffu },
	{ "IMAGE", "highres", 3, { "544P SMOOTH", "544P SHARP", "448P" }, { "1", "1", "0" },
	  { { "Renders at native 544p with smooth filtering and no double scale.", "Recommended." },
	    { "Renders at native 544p with sharp pixel-art filtering.", NULL },
	    { "Original 448p PS2 resolution (fastest GPU load).", NULL } },
	  0xffe096ffu, 0xf09628ffu },
	{ "TOUCH BUTTONS", NULL, 2, { "OFF", "ON" }, { "0", "1" },
	  { { "The iPhone's touch buttons are not drawn in matches.", NULL },
	    { "The iPhone's touch buttons are drawn in matches.", NULL } },
	  0xffc878ffu, 0xff6e28ffu },
	{ "SECRET FACTOR", "nounlock", 2, { "UNLOCKED", "LOCKED" }, { "0", "1" },
	  { { "Every character, color, stage and picture of the Secret", "Factor is open from the start." },
	    { "Buy them in the Secret Factor with points, as in the original.", "What a save has already opened stays open." } },
	  0xffb4f0ffu, 0xf050c8ffu },
};

enum { CT_CLASSIC, CT_IOS, CT_CUSTOM, NCT };
static const char *const controls_shown[NCT] = { "CLASSIC", "IOS", "CUSTOM" };
static const char *const controls_conf[NCT] = { "classic", "ios", "custom" };

static int value[NOPTS], value0[NOPTS], controls, controls0, dont_show, dont_show0;
static uint8_t cust[MVC2_NBTN], cust0[MVC2_NBTN];   /* CUSTOM's buttons (MVC2_ACT_*) */

static void options_read(void)
{
	value[OPT_FPS] = svc_switch_file("60fps") ? 0 : 1;
	const char *s = svc_option_text("gamespeed");
	value[OPT_SPEED] = !s ? 4 : !strcasecmp(s, "ios") || !strcasecmp(s, "smooth") ? 0 : !strcasecmp(s, "normal") ? 1
	                 : !strcasecmp(s, "turbo1") || !strcasecmp(s, "turbo") ? 2 : !strcasecmp(s, "turbo2") ? 3 : 4;
	s = svc_option_text("screen");
	if (s)
		value[OPT_SCREEN] = !strcasecmp(s, "stretched") || !strcasecmp(s, "stretch") ? 1
		                  : !strcasecmp(s, "original") || !strcasecmp(s, "4:3") ? 2 : 0;
	else
		value[OPT_SCREEN] = svc_switch_file("widescreen") ? 0 : 2;
	s = svc_option_text("borders");
	value[OPT_BORDERS] = (s && (!strcasecmp(s, "off") || !strcasecmp(s, "0") || !strcasecmp(s, "none") ||
	                            !strcasecmp(s, "false") || !strcasecmp(s, "no"))) ? 1 : 0;
	int hr = svc_option_int("highres", 1) != 0;
	s = svc_option_text("filter");
	int sharp = s && !strcasecmp(s, "sharp");
	value[OPT_IMAGE] = !hr ? 2 : sharp ? 1 : 0;
	value[OPT_PAD] = svc_switch_file("showpad") ? 1 : 0;
	value[OPT_UNLOCK] = svc_switch_file("nounlock") ? 1 : 0;
	s = svc_option_text("controls");
	controls = !s ? CT_CLASSIC : !strcasecmp(s, "ios") ? CT_IOS : !strcasecmp(s, "custom") ? CT_CUSTOM : CT_CLASSIC;
	for (int i = 0; i < MVC2_NBTN; i++)
		cust[i] = (uint8_t)mvc2_action_parse(svc_option_text(mvc2_btn_key[i]), mvc2_btn_default[i]);
	dont_show = svc_option_int("setupmenu", 1) == 0;
	memcpy(value0, value, sizeof(value));
	memcpy(cust0, cust, sizeof(cust));
	controls0 = controls;
	dont_show0 = dont_show;
}

/* conf.ini and the showpad file as chosen; 1 when conf.ini changed */
static int options_write(void)
{
	const char *keys[NOPTS + 4 + MVC2_NBTN], *vals[NOPTS + 4 + MVC2_NBTN];
	static char cust_text[MVC2_NBTN][40];
	int n = 0;
	for (int i = 0; i < NOPTS; i++) {
		if (value[i] == value0[i])
			continue;
		if (i == OPT_IMAGE) {
			keys[n] = "highres";
			vals[n++] = value[i] == 2 ? "0" : "1";
			keys[n] = "filter";
			vals[n++] = value[i] == 1 ? "sharp" : "smooth";
			continue;
		}
		if (opts[i].key || svc_option_text("showpad")) {   /* showpad: a conf.ini line, if it has one */
			keys[n] = opts[i].key ? opts[i].key : "showpad";
			vals[n++] = opts[i].conf[value[i]];
			if (i == OPT_SCREEN) {   /* keep legacy widescreen in sync */
				keys[n] = "widescreen";
				vals[n++] = value[i] == 2 ? "0" : "1";
			}
		} else if (value[i]) {
			SceUID fd = sceIoOpen(DATA_DIR "/showpad", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
			if (fd >= 0)
				sceIoClose(fd);
		} else
			sceIoRemove(DATA_DIR "/showpad");
	}
	if (controls != controls0) {
		keys[n] = "controls";
		vals[n++] = controls_conf[controls];
	}
	for (int i = 0; i < MVC2_NBTN; i++)
		if (cust[i] != cust0[i]) {
			keys[n] = mvc2_btn_key[i];
			vals[n++] = mvc2_action_conf(cust[i], cust_text[i], sizeof(cust_text[i]));
		}
	if (dont_show != dont_show0) {
		keys[n] = "setupmenu";
		vals[n++] = dont_show ? "0" : "1";
	}
	return n && svc_conf_set(keys, vals, n) == 0;
}

/* ---- the two pages ------------------------------------------------------------------ */

#define ROW_Y 124
#define ROW_STEP 54
#define ROW_H 46
#define P1_ROW_Y 98
#define P1_ROW_STEP 43
#define P1_ROW_H 38

enum { P1_NEXT = NOPTS, P1_ROWS };                     /* page 1: the options, then NEXT */
enum { P2_TYPE, P2_BOX, P2_BACK, P2_START, P2_ROWS };  /* page 2 */

typedef struct {
	float x, y, w, h;
} box;

static box p1_row(int i)
{
	box b = { 300 - i * 12.0f, P1_ROW_Y + i * P1_ROW_STEP, i == P1_NEXT ? 240 : 620, P1_ROW_H };
	return b;
}

static const box p2_rows[P2_ROWS] = {
	{ 300, 112, 620, ROW_H }, { 30, 466, 400, 38 }, { 556, 466, 150, ROW_H }, { 722, 466, 212, ROW_H },
};

static int hit(box b, float x, float y)
{
	return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h;
}

/* a pill with its label, and its value when it has one */
static void row(box b, int lit, const char *label, uint32_t top, uint32_t bottom, const char *val, float label_scale)
{
	pill(b.x, b.y, b.w, b.h, lit);
	float ty = b.y + (b.h - 22 * label_scale) / 2;
	if (!val) {
		text(FONT_L, label, b.x + b.w / 2, ty, label_scale, top, bottom, CENTER);
		return;
	}
	text(FONT_L, label, b.x + 34, ty, label_scale, top, bottom, LEFT);
	float right = b.x + b.w - 44, w = text(FONT_L, val, right, ty, label_scale, 0xffffffff, 0xbecdebffu, RIGHT);
	if (lit) {
		arrow(right - w - 22, b.y + b.h / 2, -1, 0xffe600ffu);
		arrow(b.x + b.w - 24, b.y + b.h / 2, 1, 0xffe600ffu);
	}
}

static void description(const char *a, const char *b)
{
	panel(24, 450, 912, 82);
	if (a)
		text(FONT_D, a, 46, b ? 460 : 476, 1.0f, 0xffffffff, 0xdce6ffffu, LEFT);
	if (b)
		text(FONT_D, b, 46, 492, 1.0f, 0xffffffff, 0xdce6ffffu, LEFT);
}

static void page1(int cur)
{
	background();
	badge("GAME", "SETUP");
	instruction("Choose the settings you wish to use.");
	for (int i = 0; i < NOPTS; i++)
		row(p1_row(i), cur == i, opts[i].label, opts[i].top, opts[i].bottom, opts[i].shown[value[i]], 1.05f);
	row(p1_row(P1_NEXT), cur == P1_NEXT, "NEXT", 0xff7c70ffu, 0xe61414ffu, NULL, 1.05f);
	if (cur < NOPTS)
		description(opts[cur].desc[value[cur]][0], opts[cur].desc[value[cur]][1]);
	else
		description("Go on to the controls.", NULL);
}

/* the PS Vita picture: where it is and its buttons (tools/make_setup_art.py) */
#define VITA_X 265.0f
#define VITA_Y 166.0f
#define VITA_S 0.84f
#define VX(x) (VITA_X + (x) * VITA_S)
#define VY(y) (VITA_Y + (y) * VITA_S)

/* a key's name (label font, yellow) and what it does (description font),
 * with a line to the button at ax, ay; side LEFT: the pair ends at x */
static void label(int side, float x, float y, const char *key, const char *what, float ax, float ay)
{
	const float ks = 0.75f, ds = 0.8f, gap = 8;
	const float kw = text_width(FONT_L, key, ks), dw = text_width(FONT_D, what, ds);
	float kx = side == LEFT ? x - kw - gap - dw : x;
	line(side == LEFT ? x + 6 : x - 6, y, ax, ay, 2, 0xffffffd0u);
	rect(ax - 3, ay - 3, 6, 6, 0xffff00ffu);
	text(FONT_L, key, kx, y - 22 * ks / 2, ks, 0xffff64ffu, 0xffc800ffu, LEFT);
	text(FONT_D, what, kx + kw + gap, y - 24 * ds / 2, ds, 0xffffffff, 0xdce6ffffu, LEFT);
}

/* a face button's symbol (FONT.TM2's ^N ^O ^P ^Q cells) and what it does */
static void face_label(float x, float y, int cell, uint32_t color, const char *what)
{
	sprite(t_symbols, cell * 16, 96, 16, 16, x, y - 11, 22, 22, color, color);
	text(FONT_D, what, x + 30, y - 24 * 0.8f / 2, 0.8f, 0xffffffff, 0xdce6ffffu, LEFT);
}

/* ---- CUSTOM's buttons ----------------------------------------------------------------- */

/* the choices BUTTON CONFIG goes through (conf.ini may hold any other set) */
static const uint8_t ACT_CHOICES[] = {
	0, MVC2_ACT_LP, MVC2_ACT_HP, MVC2_ACT_LK, MVC2_ACT_HK, MVC2_ACT_A1, MVC2_ACT_A2,
	MVC2_ACT_LP | MVC2_ACT_LK, MVC2_ACT_HP | MVC2_ACT_HK, MVC2_ACT_LP | MVC2_ACT_HP, MVC2_ACT_LK | MVC2_ACT_HK,
	MVC2_ACT_A1 | MVC2_ACT_A2,
};
#define NACT_CHOICES (int)(sizeof(ACT_CHOICES) / sizeof(ACT_CHOICES[0]))

static const char *const ACT_SHORT[6] = { "LP", "HP", "LK", "HK", "ASSIST A", "ASSIST B" };
static const char *const ACT_LONG[6] = { "Light Punch", "Heavy Punch", "Light Kick", "Heavy Kick", "Assist A", "Assist B" };

/* the label font's name of a set: LP, LP+HK, ASSIST A+B, NONE */
static const char *act_short(unsigned act, char *buf, size_t n)
{
	if (act == (MVC2_ACT_A1 | MVC2_ACT_A2))
		return "ASSIST A+B";
	size_t len = 0;
	buf[0] = 0;
	for (int i = 0; i < 6; i++)
		if (act & (1u << i))
			len += snprintf(buf + len, len < n ? n - len : 0, "%s%s", len ? "+" : "", ACT_SHORT[i]);
	return len ? buf : "NONE";
}

/* the description font's: one action by its name, a set as the label font's */
static const char *act_long(unsigned act, char *buf, size_t n)
{
	if (!act)
		return "Nothing";
	if (act == (MVC2_ACT_A1 | MVC2_ACT_A2))
		return "Assist A+B";
	for (int i = 0; i < 6; i++)
		if (act == 1u << i)
			return ACT_LONG[i];
	return act_short(act, buf, n);
}

/* what a set does, for the description box */
static const char *act_help(unsigned act)
{
	switch (act) {
	case 0: return "Nothing in a match.";
	case MVC2_ACT_LP: return "Light Punch.";
	case MVC2_ACT_HP: return "Heavy Punch.";
	case MVC2_ACT_LK: return "Light Kick.";
	case MVC2_ACT_HK: return "Heavy Kick.";
	case MVC2_ACT_A1: return "Assist A: calls the first partner.";
	case MVC2_ACT_A2: return "Assist B: calls the second partner.";
	case MVC2_ACT_LP | MVC2_ACT_LK: return "Light Punch and Light Kick at once.";
	case MVC2_ACT_HP | MVC2_ACT_HK: return "Heavy Punch and Heavy Kick at once: a partner comes in.";
	case MVC2_ACT_LP | MVC2_ACT_HP: return "Light Punch and Heavy Punch at once.";
	case MVC2_ACT_LK | MVC2_ACT_HK: return "Light Kick and Heavy Kick at once.";
	case MVC2_ACT_A1 | MVC2_ACT_A2: return "Both assists: the Variable Combination (3-character hyper combo).";
	}
	return "These buttons at once (set in conf.ini).";
}

static int act_next(unsigned act, int step)
{
	int i = 0;
	while (i < NACT_CHOICES && ACT_CHOICES[i] != act)
		i++;
	if (i == NACT_CHOICES)   /* a set from conf.ini: to the first choice */
		return ACT_CHOICES[step > 0 ? 0 : NACT_CHOICES - 1];
	return ACT_CHOICES[(i + step + NACT_CHOICES) % NACT_CHOICES];
}

static void page2(int cur)
{
	char b0[32], b1[32];
	const int ios = controls == CT_IOS, custom = controls == CT_CUSTOM;
	background();
	badge("CONTROL", "TYPE");
	instruction("Choose your control type.");
	row(p2_rows[P2_TYPE], cur == P2_TYPE, "CONTROL TYPE", 0xbef0ffffu, 0x46aaffffu, controls_shown[controls], 1.2f);

	if (t_vita)
		sprite(t_vita, 0, 0, t_vita->w, t_vita->h, VITA_X, VITA_Y, t_vita->w * VITA_S, t_vita->h * VITA_S, 0xffffffff, 0xffffffff);
	label(LEFT, 250, VY(15), "L", custom ? act_long(cust[MVC2_BTN_L], b0, sizeof(b0)) : ios ? "Assist button" : "Assist A",
	      VX(77), VY(15));
	label(LEFT, 250, VY(92), "D-PAD", "Move", VX(60), VY(92));
	label(LEFT, 250, VY(169), "LEFT STICK", "Move", VX(77), VY(169));
	label(RIGHT, 712, VY(15), "R", custom ? act_long(cust[MVC2_BTN_R], b0, sizeof(b0)) : ios ? "SP button" : "Assist B",
	      VX(435), VY(15));
	if (custom) {
		face_label(712, VY(52), 11, 0x40c896ffu, act_long(cust[MVC2_BTN_TRIANGLE], b0, sizeof(b0)));
		face_label(712, VY(52) + 26, 10, 0xff5060ffu, act_long(cust[MVC2_BTN_CIRCLE], b0, sizeof(b0)));
		face_label(712, VY(52) + 52, 13, 0x6e96ffffu, act_long(cust[MVC2_BTN_CROSS], b0, sizeof(b0)));
		face_label(712, VY(52) + 78, 12, 0xec78c8ffu, act_long(cust[MVC2_BTN_SQUARE], b0, sizeof(b0)));
	} else {
		face_label(712, VY(52), 11, 0x40c896ffu, "Heavy Punch");
		face_label(712, VY(52) + 26, 10, 0xff5060ffu, "Heavy Kick");
		face_label(712, VY(52) + 52, 13, 0x6e96ffffu, "Light Kick");
		face_label(712, VY(52) + 78, 12, 0xec78c8ffu, "Light Punch");
	}
	label(RIGHT, 712, VY(212) - 14, "START", "Pause", VX(470), VY(212));
	label(RIGHT, 712, VY(212) + 20, "SELECT", "Touch buttons", VX(437), VY(212));   /* its line passes under START */
	const float sx = VX(256), sy = VY(105);
	if (custom) {
		/* the rear panel's zones, on the picture's screen */
		char l[48], r[48];
		snprintf(l, sizeof(l), "Left: %s", act_long(cust[MVC2_BTN_REAR_L], b0, sizeof(b0)));
		snprintf(r, sizeof(r), "Right: %s", act_long(cust[MVC2_BTN_REAR_R], b1, sizeof(b1)));
		text(FONT_L, "REAR PANEL", sx, sy, 0.9f, 0xffff64ffu, 0xffc800ffu, CENTER);
		text(FONT_D, l, sx, sy + 28, 0.75f, 0xffffffff, 0xdce6ffffu, CENTER);
		text(FONT_D, r, sx, sy + 50, 0.75f, 0xffffffff, 0xdce6ffffu, CENTER);
	} else {
		/* L and R together, on the picture's screen */
		text(FONT_L, "L+R", sx, sy, 1.0f, 0xffff64ffu, 0xffc800ffu, CENTER);
		text(FONT_D, ios ? "Hyper Combo" : "Variable Combination", sx, sy + 28, 0.85f, 0xffffffff, 0xdce6ffffu, CENTER);
		text(FONT_D, ios ? "(the portrait's touch)" : "(3-character hyper combo)", sx, sy + 52, 0.68f, 0xc8d2f0ffu,
		     0xa0aad2ffu, CENTER);
	}

	const uint32_t d0 = 0xffffffff, d1 = 0xdce6ffffu;
	if (ios) {
		/* the iPhone's touch Punch and Kick send Triangle and Circle (pad bits 0x40, 0x10: memdiff in
		 * Vita3K); the PS2 game reads all four attack buttons in both types */
		text(FONT_D, "The iPhone's controls (TYPE B) have two attacks: Heavy Punch and Heavy Kick.", 40, 384, 0.8f, d0, d1,
		     LEFT);
		text(FONT_D, "Square and Cross add the light ones.  L or R with a direction: its flick.", 40, 403, 0.8f, d0, d1, LEFT);
		text(FONT_D, "L+Up: Delayed Hyper Combo.  L+Down: Variable Combination.", 40, 422, 0.8f, d0, d1, LEFT);
		text(FONT_D, "L+Forward: Variable Attack.  L+Back: Variable Counter.", 40, 441, 0.8f, d0, d1, LEFT);
	} else if (custom) {
		text(FONT_D, "Your own buttons for the matches, with the consoles' controls (TYPE A).", 40, 398, 0.8f, d0, d1, LEFT);
		face_label(40, 434, 13, 0x6e96ffffu, "on CONTROL TYPE: choose what each button does.");
	} else {
		text(FONT_D, "The consoles' controls (TYPE A): four attacks and two assists.", 40, 398, 0.8f, d0, d1, LEFT);
		text(FONT_D, "L+R with only 1 level: the point character's hyper combo.", 40, 422, 0.8f, d0, d1, LEFT);
	}

	/* the check box, BACK and START GAME */
	box b = p2_rows[P2_BOX];
	if (cur == P2_BOX)
		pill(b.x - 8, b.y - 4, b.w + 16, b.h + 8, 1);
	if (t_box)
		sprite(t_box, 0, 0, t_box->w, t_box->h, b.x + 4, b.y + 4, 30, 30, 0xffffffff, 0xffffffff);
	else {
		rect(b.x + 4, b.y + 4, 30, 30, 0xffffffff);
		frame(b.x + 4, b.y + 4, 30, 30, 2, 0x000000ffu);
	}
	if (dont_show) {
		if (t_check)
			sprite(t_check, 0, 0, t_check->w, t_check->h, b.x + 8, b.y + 6, 28, 24, 0xffffffff, 0xffffffff);
		else
			rect(b.x + 12, b.y + 12, 14, 14, 0x000000ffu);
	}
	text(FONT_D, "Don't show this again at startup", b.x + 44, b.y + 7, 0.9f, 0xffffffff, 0xdce6ffffu, LEFT);
	text(FONT_D, "Hold SELECT while the game starts to see this menu again.", b.x + 4, b.y + 46, 0.7f, 0xc8d2f0ffu,
	     0xa0aad2ffu, LEFT);
	row(p2_rows[P2_BACK], cur == P2_BACK, "BACK", 0xd2c8ffffu, 0x8c78ffffu, NULL, 1.1f);
	row(p2_rows[P2_START], cur == P2_START, "START GAME", 0xff7c70ffu, 0xe61414ffu, NULL, 1.1f);
}

/* ---- page 3: BUTTON CONFIG, CUSTOM's buttons ------------------------------------------
 * the face buttons in the left column, L, R and the rear zones in the right,
 * then DEFAULT (CLASSIC's buttons) and BACK; left and right change a button's
 * action, cross goes to the next one */
enum { P3_DEFAULT = MVC2_NBTN, P3_BACK, P3_ROWS };

static box p3_row(int i)
{
	if (i < P3_DEFAULT) {
		box b = { i < 4 ? 40.0f : 490.0f, 176.0f + (i % 4) * 54, 430, ROW_H };
		return b;
	}
	box b = { i == P3_DEFAULT ? 490.0f : 710.0f, 392, 210, ROW_H };
	return b;
}

static const char *const BTN_LABEL[MVC2_NBTN] = { NULL, NULL, NULL, NULL, "L", "R", "REAR LEFT", "REAR RIGHT" };
static const int BTN_CELL[4] = { 12, 11, 13, 10 };   /* FONT.TM2's square, triangle, cross, circle */
static const uint32_t BTN_COLOR[4] = { 0xec78c8ffu, 0x40c896ffu, 0x6e96ffffu, 0xff5060ffu };

static void page3(int cur)
{
	char v[40];
	background();
	badge("BUTTON", "CONFIG");
	instruction("Choose your buttons.");
	for (int i = 0; i < MVC2_NBTN; i++) {
		box b = p3_row(i);
		const int lit = cur == i;
		const float cy = b.y + b.h / 2, sc = 0.95f, ty = b.y + (b.h - 22 * sc) / 2;
		pill(b.x, b.y, b.w, b.h, lit);
		if (BTN_LABEL[i])
			text(FONT_L, BTN_LABEL[i], b.x + 30, ty, sc, 0xffff64ffu, 0xffc800ffu, LEFT);
		else
			sprite(t_symbols, BTN_CELL[i] * 16, 96, 16, 16, b.x + 30, cy - 13, 26, 26, BTN_COLOR[i], BTN_COLOR[i]);
		float right = b.x + b.w - 44;
		float w = text(FONT_L, act_short(cust[i], v, sizeof(v)), right, ty, sc, 0xffffffff, 0xbecdebffu, RIGHT);
		if (lit) {
			arrow(right - w - 22, cy, -1, 0xffe600ffu);
			arrow(b.x + b.w - 24, cy, 1, 0xffe600ffu);
		}
	}
	row(p3_row(P3_DEFAULT), cur == P3_DEFAULT, "DEFAULT", 0xbef0ffffu, 0x46aaffffu, NULL, 1.1f);
	row(p3_row(P3_BACK), cur == P3_BACK, "BACK", 0xd2c8ffffu, 0x8c78ffffu, NULL, 1.1f);
	if (cur == MVC2_BTN_REAR_L || cur == MVC2_BTN_REAR_R)
		description(act_help(cust[cur]), cur == MVC2_BTN_REAR_L
		                                      ? "Rear touch panel, upper left half (your left hand's fingers)."
		                                      : "Rear touch panel, upper right half (your right hand's fingers).");
	else if (cur < MVC2_NBTN)
		description(act_help(cust[cur]), NULL);
	else if (cur == P3_DEFAULT)
		description("Back to CLASSIC's buttons: four attacks, L Assist A, R Assist B,", "and nothing on the rear panel.");
	else
		description("Back to the control type.", NULL);
}

/* ---- the menu ------------------------------------------------------------------------- */

static int assets_load(const char *bundle_dir)
{
	char path[320];
	uint32_t n;
	int ok = 1;
	image im = { 0 };

	snprintf(path, sizeof(path), "%s/mvsc2/DM0CTEX.BIN", bundle_dir);
	uint8_t *d = read_file(path, &n);
	if (d && tex_entry(d, n, 5, &im) == 0) {
		t_marble = gfx_texture_from_rgba(im.px, im.w, im.h);
		image_free(&im);
	}
	if (d && tex_entry(d, n, 14, &im) == 0) {
		t_pills = gfx_texture_from_rgba(im.px, im.w, im.h);
		image_free(&im);
	}
	if (d && tex_entry(d, n, 16, &im) == 0) {
		t_plate = gfx_texture_from_rgba(im.px, im.w, im.h);
		image_free(&im);
	}
	if (!d || tex_entry(d, n, 6, &font_src[1]) < 0)
		ok = 0;
	free(d);

	snprintf(path, sizeof(path), "%s/mvsc2/DM15TEX.BIN", bundle_dir);
	d = read_file(path, &n);
	if (!d || tex_entry(d, n, 1, &font_src[0]) < 0)
		ok = 0;
	free(d);

	snprintf(path, sizeof(path), "%s/mvsc2/MEMORYFONT.TM2", bundle_dir);
	d = read_file(path, &n);
	if (d && tim2_decode(d, n, &font_src[2]) == 0) {
		for (int i = 0; i < font_src[2].w * font_src[2].h; i++)   /* black glyphs, white rims: inverted */
			for (int c = 0; c < 3; c++)
				font_src[2].px[i * 4 + c] = 255 - font_src[2].px[i * 4 + c];
	} else
		ok = 0;
	free(d);

	snprintf(path, sizeof(path), "%s/mvsc2/FONT.TM2", bundle_dir);
	d = read_file(path, &n);
	if (d && tim2_decode(d, n, &im) == 0) {
		t_symbols = gfx_texture_from_rgba(im.px, im.w, im.h);
		image_free(&im);
	}
	free(d);

	snprintf(path, sizeof(path), "%s/mvsc2/padmvsc2.png", bundle_dir);
	if (load_png(path, &font_src[3]) < 0)
		ok = 0;

	snprintf(path, sizeof(path), "%s/resourcelauncher/option_window.png", bundle_dir);
	if (load_png(path, &im) == 0) {
		t_box = upload_crop(&im, 384, 44, 30, 30);
		t_check = upload_crop(&im, 416, 45, 25, 22);
		image_free(&im);
	}

	if (load_png("app0:setup/vita.png", &im) == 0) {
		t_vita = gfx_texture_from_rgba(im.px, im.w, im.h);
		image_free(&im);
	}

	fonts[FONT_L] = (font_def){ mfont_L, sizeof(mfont_L) / sizeof(mfont_L[0]), MFONT_L_TRACK, MFONT_L_SPACE, 22,
	                            { &font_src[0], &font_src[1] }, 1, 0 };
	fonts[FONT_D] = (font_def){ mfont_D, sizeof(mfont_D) / sizeof(mfont_D[0]), MFONT_D_TRACK, MFONT_D_SPACE, 24,
	                            { &font_src[2], &font_src[2] }, 0, 0 };
	fonts[FONT_I] = (font_def){ mfont_I, sizeof(mfont_I) / sizeof(mfont_I[0]), MFONT_I_TRACK, MFONT_I_SPACE, 17,
	                            { &font_src[3], &font_src[3] }, 0, 1 };
	tlog("setup: pictures %s%s%s%s%s%s%s, fonts %s", t_marble ? "marble " : "", t_pills ? "pills " : "",
	     t_plate ? "plate " : "", t_symbols ? "symbols " : "", t_box ? "box " : "", t_check ? "check " : "",
	     t_vita ? "vita" : "(no app0:setup/vita.png)", ok ? "ok" : "MISSING");
	return ok && t_marble && t_pills ? 0 : -1;
}

static void assets_free(void)
{
	texts_free();
	texture **ts[] = { &t_marble, &t_pills, &t_plate, &t_symbols, &t_box, &t_check, &t_vita };
	for (unsigned i = 0; i < sizeof(ts) / sizeof(ts[0]); i++) {
		gfx_free_texture(*ts[i]);
		*ts[i] = NULL;
	}
	for (int i = 0; i < 4; i++)
		image_free(&font_src[i]);
}

static char setup_bundle[256];   /* for ui_open (the online lobby) */

int mvc2_setup_run(const char *bundle_dir)
{
	snprintf(setup_bundle, sizeof(setup_bundle), "%s", bundle_dir);
	SceCtrlData pad;
	memset(&pad, 0, sizeof(pad));
	sceCtrlPeekBufferPositive(0, &pad, 1);
	int asked = svc_option_int("setupmenu", 1) != 0, select = (pad.buttons & SCE_CTRL_SELECT) != 0;
	if (!asked && !select)
		return 0;
	tlog("setup: menu (%s)", asked ? "setupmenu on" : "SELECT held");
	if (assets_load(bundle_dir) < 0) {
		tlog("setup: game pictures missing: menu skipped");
		assets_free();
		return 0;
	}
	options_read();
	input_init();

	int page = 0, cur = 0, armed = 0, done = 0;
	input_state in;
	while (!done) {
		input_poll(&in);
		if (!armed)
			armed = !in.held && !in.ntouch;   /* SELECT held at the start is no press */
		else {
			int rows = page == 2 ? P3_ROWS : page ? P2_ROWS : P1_ROWS, act = 0, step = 0;
			if (input_repeat(&in, SCE_CTRL_UP))
				cur = (cur + rows - 1) % rows;
			if (input_repeat(&in, SCE_CTRL_DOWN))
				cur = (cur + 1) % rows;
			if (input_repeat(&in, SCE_CTRL_LEFT))
				step = -1;
			if (input_repeat(&in, SCE_CTRL_RIGHT))
				step = 1;
			if (in.pressed & SCE_CTRL_CROSS)
				act = 1;
			if (in.tap) {
				for (int i = 0; i < rows; i++)
					if (hit(page == 2 ? p3_row(i) : page ? p2_rows[i] : p1_row(i), in.tap_x, in.tap_y)) {
						cur = i;
						act = 1;
					}
			}
			if (in.pressed & SCE_CTRL_START)
				done = 1;
			else if (page == 0) {
				if (cur < NOPTS && (step || act)) {
					int n = opts[cur].n;
					value[cur] = (value[cur] + (step ? step : 1) + n) % n;
				} else if (cur == P1_NEXT && act) {
					page = 1;
					cur = P2_TYPE;
				}
			} else if (page == 1) {
				if (in.pressed & SCE_CTRL_CIRCLE) {
					page = 0;
					cur = P1_NEXT;
				} else if (cur == P2_TYPE && act && !step && controls == CT_CUSTOM) {
					page = 2;   /* CUSTOM: cross opens BUTTON CONFIG */
					cur = 0;
				} else if (cur == P2_TYPE && (step || act))
					controls = (controls + (step ? step : 1) + NCT) % NCT;
				else if (cur == P2_BOX && act)
					dont_show ^= 1;
				else if (cur == P2_BACK && act) {
					page = 0;
					cur = P1_NEXT;
				} else if (cur == P2_START && act)
					done = 1;
				else if (cur >= P2_BACK && step)   /* BACK and START GAME side by side */
					cur = step < 0 ? P2_BACK : P2_START;
			} else {
				if ((in.pressed & SCE_CTRL_CIRCLE) || (cur == P3_BACK && act)) {
					page = 1;
					cur = P2_TYPE;
				} else if (cur < MVC2_NBTN && (step || act))
					cust[cur] = (uint8_t)act_next(cust[cur], step ? step : 1);
				else if (cur == P3_DEFAULT && act)
					memcpy(cust, mvc2_btn_default, sizeof(cust));
				else if (cur >= P3_DEFAULT && step)   /* DEFAULT and BACK side by side */
					cur = step < 0 ? P3_DEFAULT : P3_BACK;
			}
		}
		gfx_begin();
		if (page == 2)
			page3(cur);
		else if (page)
			page2(cur);
		else
			page1(cur);
		gfx_present();
		frame_no++;
	}

	int changed = options_write();
	char map[256] = "";
	if (controls == CT_CUSTOM) {
		size_t len = 0;
		char one[40];
		for (int i = 0; i < MVC2_NBTN; i++)
			len += snprintf(map + len, len < sizeof(map) ? sizeof(map) - len : 0, " %s=%s", mvc2_btn_key[i] + 4,
			                mvc2_action_conf(cust[i], one, sizeof(one)));
	}
	tlog("setup: done: 60fps=%s gamespeed=%s screen=%s borders=%s image=%s showpad=%s nounlock=%s controls=%s%s setupmenu=%s%s",
	     opts[OPT_FPS].conf[value[OPT_FPS]], opts[OPT_SPEED].conf[value[OPT_SPEED]], opts[OPT_SCREEN].conf[value[OPT_SCREEN]],
	     opts[OPT_BORDERS].conf[value[OPT_BORDERS]], opts[OPT_IMAGE].shown[value[OPT_IMAGE]],
	     opts[OPT_PAD].conf[value[OPT_PAD]], opts[OPT_UNLOCK].conf[value[OPT_UNLOCK]], controls_conf[controls], map,
	     dont_show ? "0" : "1", changed ? "" : " (conf.ini unchanged)");
	assets_free();
	/* black frames for the rest of the start, and the buttons let go first, so
	 * that the press that started the game is not the game's */
	for (int i = 0; i < 120; i++) {
		input_poll(&in);
		gfx_begin();
		gfx_present();
		if (i >= 3 && !in.held && !in.ntouch)
			break;
	}
	return changed;
}

/* ---- the same pieces for the online lobby (mvc2_lobby.c) ------------------
 * Drawn over the game's frame (uikit/alert.c's overlay_draw_with: the same
 * 960x544 projection as gfx_begin's). The pictures are loaded when the lobby
 * first draws and freed when it closes. */
static int ui_ready;

int ui_open(void)
{
	if (ui_ready)
		return 0;
	if (!setup_bundle[0] || assets_load(setup_bundle) < 0) {
		assets_free();
		return -1;
	}
	ui_ready = 1;
	return 0;
}

void ui_close(void)
{
	if (ui_ready) {
		assets_free();
		ui_ready = 0;
	}
}

void ui_tick(void) { frame_no++; }
void ui_background(void) { background(); }
void ui_badge(const char *l1, const char *l2) { badge(l1, l2); }
void ui_instruction(const char *s) { instruction(s); }
void ui_description(const char *a, const char *b) { description(a, b); }
void ui_panel(float x, float y, float w, float h) { panel(x, y, w, h); }
void ui_pill(float x, float y, float w, float h, int lit) { pill(x, y, w, h, lit); }
float ui_text_width(int font, const char *s, float scale) { return text_width(font, s, scale); }
void ui_hint(float x, float y, int cell, uint32_t color, const char *what) { face_label(x, y, cell, color, what); }

float ui_text(int font, const char *s, float x, float y, float scale, uint32_t top, uint32_t bottom, int align)
{
	return text(font, s, x, y, scale, top, bottom, align);
}

/* a pill with its label, and its value at the right (no arrows: not a choice) */
void ui_row(float x, float y, float w, float h, int lit, const char *label, uint32_t top, uint32_t bottom, const char *val,
            float scale)
{
	pill(x, y, w, h, lit);
	float ty = y + (h - 22 * scale) / 2;
	if (!val) {
		text(FONT_L, label, x + w / 2, ty, scale, top, bottom, CENTER);
		return;
	}
	text(FONT_L, label, x + 34, ty, scale, top, bottom, LEFT);
	text(FONT_L, val, x + w - 34, ty, scale, 0xffffffff, 0xbecdebffu, RIGHT);
}

/* ---- side borders for 4:3 screens (gles.c: present_display) --------------------------
 * Drawn behind the 4:3 picture when borders=marble (default). Uses a player's
 * ux0:data/mvc2/border.png if present, else the game's own DM0CTEX.BIN marble
 * tile (entry 5) tinted in MVC2's deep blue with a subtle edge accent. */
static texture *t_border;
static int border_kind;   /* 0 uninitialized, 1 custom png, 2 marble tile, -1 none */

static void border_load(void)
{
	image im = { 0 };
	if (load_png(DATA_DIR "/border.png", &im) == 0) {
		t_border = gfx_texture_from_rgba(im.px, im.w, im.h);
		image_free(&im);
		if (t_border) {
			border_kind = 1;
			tlog("gles: custom side border loaded from " DATA_DIR "/border.png");
			return;
		}
	}
	if (setup_bundle[0]) {
		char path[320];
		uint32_t n;
		snprintf(path, sizeof(path), "%s/mvsc2/DM0CTEX.BIN", setup_bundle);
		uint8_t *d = read_file(path, &n);
		if (d && tex_entry(d, n, 5, &im) == 0) {
			t_border = gfx_texture_from_rgba(im.px, im.w, im.h);
			image_free(&im);
		}
		free(d);
		if (t_border) {
			border_kind = 2;
			tlog("gles: MVC2 marble side borders loaded");
			return;
		}
	}
	border_kind = -1;
}

void mvc2_border_draw(float rx, float rw)
{
	if (!border_kind)
		border_load();
	if (border_kind < 0 || !t_border)
		return;
	const float right_x = rx + rw, right_w = SCREEN_W - right_x;
	if (border_kind == 1) {
		float u0 = rx / (float)SCREEN_W, u1 = right_x / (float)SCREEN_W;
		const float lxy[8] = { 0, 0, rx, 0, 0, SCREEN_H, rx, SCREEN_H };
		const float luv[8] = { 0, 0, u0, 0, 0, 1, u0, 1 };
		const float rxy[8] = { right_x, 0, SCREEN_W, 0, right_x, SCREEN_H, SCREEN_W, SCREEN_H };
		const float ruv[8] = { u1, 0, 1, 0, u1, 1, 1, 1 };
		uint8_t col[16];
		rgba4(col, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu);
		draw_verts(GL_TRIANGLE_STRIP, t_border, lxy, luv, col, 4);
		draw_verts(GL_TRIANGLE_STRIP, t_border, rxy, ruv, col, 4);
		return;
	}
	/* marble tile in two vertical halves per pillar over dark blue */
	rect(0, 0, rx, SCREEN_H, 0x040a44ffu);
	rect(right_x, 0, right_w, SCREEN_H, 0x040a44ffu);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	const float hh = SCREEN_H * 0.5f;
	for (int row_i = 0; row_i < 2; row_i++) {
		float y0 = row_i * hh, y1 = y0 + hh;
		uint32_t outer = 0xb4c8ff48u, inner = 0xdce6ff90u;
		const float lxy[8] = { 0, y0, rx, y0, 0, y1, rx, y1 };
		const float luv[8] = { 0, 0, 0.45f, 0, 0, 1, 0.45f, 1 };
		uint8_t lc[16];
		rgba4(lc, outer, inner, outer, inner);
		draw_verts(GL_TRIANGLE_STRIP, t_border, lxy, luv, lc, 4);

		const float rxy[8] = { right_x, y0, SCREEN_W, y0, right_x, y1, SCREEN_W, y1 };
		const float ruv[8] = { 0.55f, 0, 1.0f, 0, 0.55f, 1, 1.0f, 1 };
		uint8_t rc[16];
		rgba4(rc, inner, outer, inner, outer);
		draw_verts(GL_TRIANGLE_STRIP, t_border, rxy, ruv, rc, 4);
	}
	/* clean blue-silver frame lines separating the 4:3 picture from the pillars */
	rect(rx - 3.0f, 0, 3.0f, SCREEN_H, 0x4878e0d0u);
	rect(right_x, 0, 3.0f, SCREEN_H, 0x4878e0d0u);
	glDisable(GL_BLEND);
}
