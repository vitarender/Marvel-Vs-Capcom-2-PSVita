/* PS Vita input state interface. */
#ifndef INPUT_H
#define INPUT_H

#include <stdint.h>

#define MAX_TOUCH 10   /* the panel's 6 fingers plus scripted and virtual ones */

typedef struct {
	int id;
	float x, y; /* screen pixels, 960x544 */
} touch_point;

typedef struct {
	uint32_t held, pressed, released; /* SCE_CTRL_* masks; the left stick also counts as the d-pad */
	uint32_t raw;            /* the buttons as pressed (no d-pad bits from the stick) */
	uint8_t lx, ly, rx, ry;  /* analog sticks, 0..255 (128 centre, 0 left/up) */
	int ntouch;
	touch_point touch[MAX_TOUCH];
	/* single-finger gesture helpers for the menus (screen pixels) */
	int tap;                 /* a touch ended this frame without moving much */
	float tap_x, tap_y;
	int dragging;
	float drag_dy;           /* vertical movement since last frame */
	float down_x, down_y;    /* where the current touch started */
	int down;                /* a touch began this frame */
	unsigned rear;           /* INPUT_REAR_*: the rear panel's zones touched (input_rear on) */
} input_state;

/* the rear touch panel's upper half, its left and right as seen from the
 * front (the left hand's fingers on the left) */
#define INPUT_REAR_LEFT 1u
#define INPUT_REAR_RIGHT 2u

void input_init(void);
void input_poll(input_state *in);
/* samples the rear touch panel into in->rear from now on */
void input_rear(int on);

/* The game's own use of the buttons (services/mvc2_input.c), called by
 * uikit/touch.c once per frame with the frame's input before the touches are
 * delivered; it may add virtual fingers to in->touch. alert: an alert has the
 * buttons this frame. */
void uikit_game_input(input_state *in, double now_ms, int alert) __attribute__((weak));
/* key repeat for menu navigation: true on press and then every ~100 ms */
int input_repeat(const input_state *in, uint32_t button);

#endif
