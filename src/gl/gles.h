/* OpenGL ES 1.1 presentation and display configuration API. */
#ifndef GLES_H
#define GLES_H

#include <stdint.h>

/* The renderbuffer -[EAGLContext renderbufferStorage:fromDrawable:] gives
 * storage: `rb` (0: the bound one) becomes the w x h drawable, RGBA8 or
 * RGB565, and a framebuffer whose color attachment is rb draws to the
 * offscreen screen image that gles_present shows. Returns 0 when no
 * renderbuffer is bound. */
int gles_bind_drawable(uint32_t rb, int w, int h, int rgba8);

/* GL_RENDERBUFFER_BINDING */
uint32_t gles_bound_renderbuffer(void);

/* -[EAGLContext initWithAPI:] made the ES 1.1 context: send the whole GL
 * state to VitaRender (it may hold the loader's message-screen state). */
void gles_context_made(void);

/* -[EAGLContext presentRenderbuffer:]: the screen image, upright and
 * aspect-correct on the 960x544 display, the alert overlay, vrenSwapBuffersEx,
 * uikit_frame_presented = 1. */
void gles_present(void);

/* Frames presented so far. */
uint32_t gles_frames_presented(void);
/* 1 once the game has enabled GL_CULL_FACE (services/mvc2_stage.c's
 * triangle lists then keep every triangle's winding). */
int gles_cull_seen(void);

/* Graphics options (conf.ini: screen=wide|stretched|original, highres=1|0,
 * filter=smooth|sharp, borders=marble|off). */
enum { GLES_ASPECT_WIDE = 0, GLES_ASPECT_STRETCHED = 1, GLES_ASPECT_ORIGINAL = 2 };
/* Current screen aspect mode (GLES_ASPECT_*). */
int gles_aspect_mode(void);
/* 1 when true widescreen (WIDE in a match) is active. */
int gles_wide_active(void);
/* Texture wrap hint from services/mvc2_gs.c: sets
 * GL_CLAMP_TO_EDGE on S and/or T for a GS texture whose CLAMP mode is CLAMP.
 * Thread-safe (written by PS2 thread, applied on replay thread). */
void gles_tex_wrap_hint(uint32_t tex_name, int clamp_s, int clamp_t);
/* services/mvc2_setup.c (weak): draws side borders when pillarboxed. */
void mvc2_border_draw(float rx, float rw) __attribute__((weak));

/* services/mvc2_perf.c's native replay of MarvelCap2Us's draw commands
 * 0x21-0x27: what the guest's handler does with its client
 * state cache bytes (`cache`: vertex, color, texcoord, 4 bytes apart), its
 * pointer calls and its glDrawArrays, from vertex records at `p`. Called
 * with the HLE lock held. 0 when it cannot (the caller runs the guest's
 * handler). */
int gles_replay_draw(unsigned cmd, uintptr_t p, int n, volatile uint8_t *cache);

/* The rectangle of the game's picture on the 960x544 screen, in pixels:
 * r = { x, y, w, h } (816x544 at x 72 for the 320x480 drawable). */
void gles_picture_rect(float r[4]);

/* A screen pixel (960x544) in the drawable, normalized: (u, v) in 0..1 with
 * the top-left origin of the drawable as the iPhone shows it, so the point of
 * the game view (whose layer is the drawable) is (u * width, v * height) of
 * its bounds. Returns 0 when the pixel is outside the picture (u and v are
 * then clamped to its edge). */
int gles_screen_to_drawable(float px, float py, float *u, float *v);

#endif
