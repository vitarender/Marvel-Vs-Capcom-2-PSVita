/* UIAlertView overlay interface. */
#ifndef ALERT_H
#define ALERT_H

#include "input.h"

void alert_overlay_draw(void);
int alert_overlay_active(void);
void alert_overlay_input(const input_state *in);
/* draw() with the box's GL state saved and put back (another overlay) */
void overlay_draw_with(void (*draw)(void));

/* the online lobby (services/mvc2_lobby.c), weak: drawn after the game's
 * frame and before the alerts; while open it has the buttons, as an alert */
int lobby_overlay_active(void) __attribute__((weak));
void lobby_overlay_input(const input_state *in) __attribute__((weak));
void lobby_overlay_draw(void) __attribute__((weak));

#endif
