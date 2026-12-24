/* Simple 2D graphics helper over VitaRender for loader and setup screens. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#include "stb_image.h"

#include "gfx.h"
#include "log.h"

#define CACHE_SIZE 1024

typedef struct {
	char key[160];
	texture *tex; /* NULL = known missing */
	int used;
} cache_entry;

static cache_entry cache[CACHE_SIZE];

static uint32_t hash_str(const char *s)
{
	uint32_t h = 2166136261u;
	while (*s)
		h = (h ^ (unsigned char)*s++) * 16777619u;
	return h;
}

static cache_entry *cache_slot(const char *key, int *found)
{
	uint32_t h = hash_str(key) % CACHE_SIZE;
	for (int i = 0; i < CACHE_SIZE; i++) {
		cache_entry *e = &cache[(h + i) % CACHE_SIZE];
		if (!e->used) { *found = 0; return e; }
		if (!strcmp(e->key, key)) { *found = 1; return e; }
	}
	*found = 0;
	return NULL;
}

static GLuint prog_2d_col, prog_2d_tex;
static GLint u_2d_col_mvp = -1, u_2d_tex_mvp = -1;
static int prog_2d_ready;

static const float ORTHO_2D[16] = {
	2.0f / SCREEN_W, 0.0f, 0.0f, 0.0f,
	0.0f, -2.0f / SCREEN_H, 0.0f, 0.0f,
	0.0f, 0.0f, -1.0f, 0.0f,
	-1.0f, 1.0f, 0.0f, 1.0f
};

static GLuint link_2d_prog(const char *vs_src, const char *fs_src, int has_uv, GLint *u_mvp)
{
	GLuint vs = glCreateShader(GL_VERTEX_SHADER);
	GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
	if (!vs || !fs)
		return 0;
	glShaderSource(vs, 1, &vs_src, NULL);
	glCompileShader(vs);
	GLint ok = 0;
	glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[256];
		glGetShaderInfoLog(vs, sizeof(log), NULL, log);
		tlog("gfx: 2D VS compile failed: %s", log);
		return 0;
	}
	glShaderSource(fs, 1, &fs_src, NULL);
	glCompileShader(fs);
	ok = 0;
	glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[256];
		glGetShaderInfoLog(fs, sizeof(log), NULL, log);
		tlog("gfx: 2D FS compile failed: %s", log);
		return 0;
	}
	GLuint p = glCreateProgram();
	glAttachShader(p, vs);
	glAttachShader(p, fs);
	glBindAttribLocation(p, 0, "aPos");
	glBindAttribLocation(p, 1, "aCol");
	if (has_uv)
		glBindAttribLocation(p, 2, "aUv");
	glLinkProgram(p);
	ok = 0;
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[256];
		glGetProgramInfoLog(p, sizeof(log), NULL, log);
		tlog("gfx: 2D prog link failed: %s", log);
		return 0;
	}
	*u_mvp = glGetUniformLocation(p, "uMVP");
	if (has_uv) {
		GLint ut = glGetUniformLocation(p, "uTex");
		if (ut >= 0) {
			glUseProgram(p);
			glUniform1i(ut, 0);
			glUseProgram(0);
		}
	}
	return p;
}

static int ensure_2d_progs(void)
{
	if (prog_2d_ready)
		return prog_2d_col != 0 && prog_2d_tex != 0;
	prog_2d_ready = 1;
	static const char *vs_col =
		"void main(\n"
		"  float2 aPos,\n"
		"  float4 aCol,\n"
		"  uniform float4x4 uMVP,\n"
		"  float4 out vPos : POSITION,\n"
		"  float4 out vCol : COLOR)\n"
		"{\n"
		"  vPos = mul(float4(aPos, 0.0, 1.0), uMVP);\n"
		"  vCol = aCol;\n"
		"}\n";
	static const char *fs_col =
		"half4 main(half4 vCol : COLOR) : COLOR\n"
		"{\n"
		"  return vCol;\n"
		"}\n";
	static const char *vs_tex =
		"void main(\n"
		"  float2 aPos,\n"
		"  float4 aCol,\n"
		"  float2 aUv,\n"
		"  uniform float4x4 uMVP,\n"
		"  float4 out vPos : POSITION,\n"
		"  float4 out vCol : COLOR,\n"
		"  float2 out vUv  : TEXCOORD0)\n"
		"{\n"
		"  vPos = mul(float4(aPos, 0.0, 1.0), uMVP);\n"
		"  vCol = aCol;\n"
		"  vUv  = aUv;\n"
		"}\n";
	static const char *fs_tex =
		"half4 main(\n"
		"  half4 vCol : COLOR,\n"
		"  float2 vUv : TEXCOORD0,\n"
		"  uniform sampler2D uTex) : COLOR\n"
		"{\n"
		"  return (half4)tex2D(uTex, vUv) * vCol;\n"
		"}\n";
	prog_2d_col = link_2d_prog(vs_col, fs_col, 0, &u_2d_col_mvp);
	prog_2d_tex = link_2d_prog(vs_tex, fs_tex, 1, &u_2d_tex_mvp);
	return prog_2d_col != 0 && prog_2d_tex != 0;
}

void gfx_draw_2d(GLenum mode, GLuint tex_id, const float *xy, const float *uv, const uint8_t *rgba, int n)
{
	if (n <= 0 || !xy || !rgba || !ensure_2d_progs())
		return;
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
	if (tex_id && uv) {
		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, tex_id);
		glUseProgram(prog_2d_tex);
		glUniformMatrix4fv(u_2d_tex_mvp, 1, GL_FALSE, ORTHO_2D);
		glEnableVertexAttribArray(0);
		glEnableVertexAttribArray(1);
		glEnableVertexAttribArray(2);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, xy);
		glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, rgba);
		glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 0, uv);
		glDrawArrays(mode, 0, n);
		glDisableVertexAttribArray(2);
		glDisableVertexAttribArray(1);
		glDisableVertexAttribArray(0);
	} else {
		glUseProgram(prog_2d_col);
		glUniformMatrix4fv(u_2d_col_mvp, 1, GL_FALSE, ORTHO_2D);
		glEnableVertexAttribArray(0);
		glEnableVertexAttribArray(1);
		glDisableVertexAttribArray(2);
		glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, xy);
		glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 0, rgba);
		glDrawArrays(mode, 0, n);
		glDisableVertexAttribArray(1);
		glDisableVertexAttribArray(0);
	}
	glUseProgram(0);
}

void gfx_init(void)
{
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	ensure_2d_progs();
}

static void quad(float x, float y, float w, float h, GLuint tex_id, uint32_t color);

void gfx_begin(void)
{
	glBindFramebuffer(GL_FRAMEBUFFER, 0);
	glViewport(0, 0, SCREEN_W, SCREEN_H);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_CULL_FACE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	/* opaque black background over the whole screen */
	quad(-UI_OX / UI_SCALE, 0, SCREEN_W / UI_SCALE, SCREEN_H / UI_SCALE, 0, 0x000000ffu);
}

void gfx_present(void)
{
	vrenSwapBuffers(true);
}

static texture *upload(GLenum format, const uint8_t *data, int w, int h)
{
	texture *t = calloc(1, sizeof(texture));
	t->w = w;
	t->h = h;
	glGenTextures(1, &t->id);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, t->id);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glTexImage2D(GL_TEXTURE_2D, 0, format, w, h, 0, format, GL_UNSIGNED_BYTE, data);
	return t;
}

texture *gfx_texture_from_rgba(const uint8_t *rgba, int w, int h) { return upload(GL_RGBA, rgba, w, h); }

texture *gfx_texture_from_alpha(const uint8_t *a8, int w, int h)
{
	size_t n = (size_t)w * (size_t)h;
	uint8_t *rgba = malloc(n * 4);
	if (!rgba)
		return upload(GL_ALPHA, a8, w, h);
	for (size_t i = 0; i < n; i++) {
		rgba[i * 4 + 0] = 255;
		rgba[i * 4 + 1] = 255;
		rgba[i * 4 + 2] = 255;
		rgba[i * 4 + 3] = a8[i];
	}
	texture *t = upload(GL_RGBA, rgba, w, h);
	free(rgba);
	return t;
}

void gfx_free_texture(texture *t)
{
	if (!t)
		return;
	glDeleteTextures(1, &t->id);
	free(t);
}

static texture *load_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	uint8_t *buf = n > 0 ? malloc(n) : NULL;
	size_t got = buf ? fread(buf, 1, n, f) : 0;
	fclose(f);
	if (!buf || got != (size_t)n) {
		free(buf);
		return NULL;
	}
	int w, h, c;
	uint8_t *px = stbi_load_from_memory(buf, (int)n, &w, &h, &c, 4);
	free(buf);
	if (!px) {
		tlog("gfx: cannot decode %s", path);
		return NULL;
	}
	texture *t = upload(GL_RGBA, px, w, h);
	stbi_image_free(px);
	return t;
}

texture *gfx_image(const char *path)
{
	int found;
	cache_entry *e = cache_slot(path, &found);
	if (found)
		return e->tex;
	texture *t = load_file(path);
	if (e) {
		e->used = 1;
		snprintf(e->key, sizeof(e->key), "%s", path);
		e->tex = t;
	}
	return t;
}

texture *gfx_image_budget(const char *path, int *budget)
{
	int found;
	cache_entry *e = cache_slot(path, &found);
	if (found)
		return e->tex;
	if (*budget <= 0)
		return NULL;
	(*budget)--;
	return gfx_image(path);
}

/* Clipping is done here on the CPU (every UI quad is axis aligned) instead
 * of with glScissor: VitaRender implements the scissor with a stencil mask that
 * Vita3K does not reproduce. */
static int clip_on;
static float clip_x0, clip_y0, clip_x1, clip_y1; /* dp */

static void quad(float x, float y, float w, float h, GLuint tex_id, uint32_t color)
{
	float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
	if (clip_on) {
		float x0 = x > clip_x0 ? x : clip_x0, y0 = y > clip_y0 ? y : clip_y0;
		float x1 = x + w < clip_x1 ? x + w : clip_x1, y1 = y + h < clip_y1 ? y + h : clip_y1;
		if (x1 <= x0 || y1 <= y0 || w <= 0 || h <= 0)
			return;
		u0 = (x0 - x) / w;
		u1 = (x1 - x) / w;
		v0 = (y0 - y) / h;
		v1 = (y1 - y) / h;
		x = x0;
		y = y0;
		w = x1 - x0;
		h = y1 - y0;
	}
	float X = UI_OX + x * UI_SCALE, Y = y * UI_SCALE, W = w * UI_SCALE, H = h * UI_SCALE;
	const float v[8] = { X, Y, X + W, Y, X, Y + H, X + W, Y + H };
	const float tc[8] = { u0, v0, u1, v0, u0, v1, u1, v1 };
	uint8_t c[16];
	for (int i = 0; i < 4; i++) {
		c[i * 4 + 0] = color >> 24;
		c[i * 4 + 1] = color >> 16;
		c[i * 4 + 2] = color >> 8;
		c[i * 4 + 3] = color;
	}
	gfx_draw_2d(GL_TRIANGLE_STRIP, tex_id, v, tex_id ? tc : NULL, c, 4);
}

void gfx_draw(texture *t, float x, float y, float w, float h, uint32_t color)
{
	if (!t)
		return;
	quad(x, y, w, h, t->id, color);
}


void gfx_rect(float x, float y, float w, float h, uint32_t color)
{
	quad(x, y, w, h, 0, color);
}

void gfx_frame(float x, float y, float w, float h, float t, uint32_t color)
{
	gfx_rect(x, y, w, t, color);
	gfx_rect(x, y + h - t, w, t, color);
	gfx_rect(x, y + t, t, h - 2 * t, color);
	gfx_rect(x + w - t, y + t, t, h - 2 * t, color);
}

void gfx_clip(float x, float y, float w, float h)
{
	clip_on = 1;
	clip_x0 = x;
	clip_y0 = y;
	clip_x1 = x + w;
	clip_y1 = y + h;
}

void gfx_unclip(void) { clip_on = 0; }

float gfx_px_to_dp_x(float px) { return (px - UI_OX) / UI_SCALE; }
float gfx_px_to_dp_y(float py) { return py / UI_SCALE; }
