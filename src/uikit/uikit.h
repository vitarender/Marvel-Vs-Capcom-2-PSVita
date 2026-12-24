/* Shared UIKit HLE state and hooks. */
#ifndef UIKIT_H
#define UIKIT_H

#include "objc.h"

#define SCREEN_W_PT 320
#define SCREEN_H_PT 480
#define SCREEN_SCALE 1

typedef struct {
	int main, launched;
	id app, delegate;            /* the delegate is not retained (assign, as in UIKit) */
	id *windows;                 /* front-most last; not retained */
	int nwindows, cap_windows;
	id key_window;
	int state;                   /* UIApplicationState: 1 inactive until launched, then 0 active */
	int status_bar_hidden, status_bar_style;
	int status_bar_orientation;  /* UIInterfaceOrientationLandscapeRight (3), as Info.plist */
	unsigned supported_orientations;
	int device_orientation;      /* UIDeviceOrientationLandscapeLeft (3): home button on the right */
	int idle_timer_disabled, network_indicator, badge, ignoring;
} uikit_app_state;

extern uikit_app_state UIAPP;

/* window list (views module): add at the front, remove, bring to front */
void uikit_window_add(id w);
void uikit_window_remove(id w);
void uikit_window_front(id w);

/* NSArray of `n` objects (+0) */
id uikit_array(const id *v, int n);

/* Post a notification on the default center (foundation/notifications.c). */
void notify_post(const char *name, id object, id user_info);

/*
 * The frame loop of UIApplicationMain calls, once per frame:
 *   uikit_input_frame(now)   the touch module: poll the touch panel and deliver events
 *   rl_frame(now)            the run loop: posts, timers, display link ticks
 * and then, when nothing presented a frame (uikit_frame_presented is still 0),
 * waits for the next vertical blank so an idle game does not spin. EAGL's
 * presentRenderbuffer: sets uikit_frame_presented. Modules that are not
 * linked yet are simply skipped (weak symbols).
 */
void uikit_input_frame(double now_ms) __attribute__((weak));
/* CADisplayLink (quartz.c), right before each callout to its target:
 * services/mvc2.c paces the game's frames there (its "60fps" switch). */
void uikit_display_link_will_fire(double now_ms) __attribute__((weak));
extern int uikit_frame_presented;
extern unsigned int uikit_turn_vcount;   /* sceDisplayGetVcount() when the loop turn began */

#endif
