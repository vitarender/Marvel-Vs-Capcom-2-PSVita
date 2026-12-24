/* MediaPlayer.framework stubs (skips intro movie playback). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "foundation/runloop.h"
#include "objc.h"

enum { STATE_STOPPED = 0, STATE_PLAYING = 1, STATE_PAUSED = 2 };             /* MPMoviePlaybackState */
enum { FINISH_PLAYBACK_ENDED = 0, FINISH_PLAYBACK_ERROR = 1 };              /* MPMovieFinishReason */
enum { LOAD_PLAYABLE = 1, LOAD_PLAYTHROUGH_OK = 2 };                        /* MPMovieLoadState */
enum { CONTROL_STYLE_FULLSCREEN = 2, SCALING_ASPECT_FIT = 1 };
enum { ORIENTATION_LANDSCAPE_RIGHT = 3, ORIENTATION_LANDSCAPE_LEFT = 4 };   /* UIInterfaceOrientation */

#define MPC_MAGIC 0x4d50434cu      /* 'MPCL' */

/* the NSString constants the game imports (X lines), set by mediaplayer_init */
uint32_t hle_MPMoviePlayerPlaybackDidFinishNotification, hle_MPMoviePlayerContentPreloadDidFinishNotification;
uint32_t hle_MPMoviePlayerDidExitFullscreenNotification;
static id reason_key;               /* MPMoviePlayerPlaybackDidFinishReasonUserInfoKey (not imported) */

void mediaplayer_init(void)
{
	hle_MPMoviePlayerPlaybackDidFinishNotification = nsstr_const("MPMoviePlayerPlaybackDidFinishNotification");
	hle_MPMoviePlayerDidExitFullscreenNotification = nsstr_const("MPMoviePlayerDidExitFullscreenNotification");
	hle_MPMoviePlayerContentPreloadDidFinishNotification = nsstr_const("MPMoviePlayerContentPreloadDidFinishNotification");
	reason_key = nsstr_const("MPMoviePlayerPlaybackDidFinishReasonUserInfoKey");
}

static void post(uint32_t name, id object, id user_info)
{
	MSG(MSG(CLS("NSNotificationCenter"), S("defaultCenter")), S("postNotificationName:object:userInfo:"), name, object,
	    user_info);
}

/* ---- MPMoviePlayerController ------------------------------------------------------ */

typedef struct {
	uint32_t magic;
	id url;                     /* retained contentURL */
	char *name;                 /* the movie's file name, for the log */
	id view;                    /* retained, made on first use */
	id background;              /* retained backgroundColor (3.x API) */
	id owner;                   /* the MPMoviePlayerViewController that made it (not retained) */
	int state;                  /* MPMoviePlaybackState */
	int started;                /* played at least once: no autoplay any more */
	int finishing;              /* a finish notification is queued */
	int finish_reason;
	int control_style, scaling_mode, movie_control_mode, repeat_mode;
	signed char autoplay, fullscreen, app_session, prepared;
	double current_time, initial_time;
} mpc_state;

static void mpc_free(void *p)
{
	mpc_state *s = p;
	free(s->name);
	free(s);
}

/* the state of an initialized player, NULL for anything else */
static mpc_state *MPC(id self)
{
	mpc_state *s = self ? objc_state(self) : NULL;
	return s && s->magic == MPC_MAGIC ? s : NULL;
}

static void set_url(mpc_state *s, id url)
{
	id old = s->url;
	s->url = objc_retain(url);
	objc_release(old);
	const char *path = url ? nsstr_utf8((id)MSG(url, S("path"))) : NULL;
	const char *slash = path ? strrchr(path, '/') : NULL;
	free(s->name);
	s->name = strdup(path ? (slash ? slash + 1 : path) : "(no movie)");
}

static void mpvc_finished(id vc);

static void preload_callout(void *arg)
{
	id self = (id)(uintptr_t)arg;
	post(hle_MPMoviePlayerContentPreloadDidFinishNotification, self, 0);
	objc_release(self);
}

static void finish_callout(void *arg)
{
	id self = (id)(uintptr_t)arg;
	mpc_state *s = MPC(self);
	if (s) {
		int reason = s->finish_reason;
		s->finishing = 0;
		s->state = STATE_STOPPED;
		s->current_time = 0;
		id number = MSG(CLS("NSNumber"), S("numberWithInt:"), reason);
		id info = MSG(CLS("NSDictionary"), S("dictionaryWithObject:forKey:"), number, reason_key);
		post(hle_MPMoviePlayerPlaybackDidFinishNotification, self, info);
		/* a presented movie view controller dismisses itself (its -dealloc clears owner) */
		s = MPC(self);
		if (s && s->owner)
			mpvc_finished(s->owner);
	}
	objc_release(self);
}

/* the movie ends: the notification on the next run loop pass */
static void queue_finish(id self, mpc_state *s, int reason)
{
	if (s->finishing)
		return;
	s->finishing = 1;
	s->finish_reason = reason;
	rl_post(finish_callout, (void *)(uintptr_t)objc_retain(self));
}

id mpc_m_init_with_url(id self, SEL _cmd, id url)
{
	(void)_cmd;
	self = SUPER("MPMoviePlayerController", self, S("init"));
	if (!self)
		return 0;
	mpc_state *s = MPC(self);
	if (!s) {
		s = calloc(1, sizeof(*s));
		if (!s) {
			objc_release(self);
			return 0;
		}
		s->magic = MPC_MAGIC;
		objc_set_state(self, s, mpc_free);
	}
	set_url(s, url);
	s->autoplay = 1;
	s->app_session = 1;
	s->control_style = CONTROL_STYLE_FULLSCREEN;
	s->scaling_mode = SCALING_ASPECT_FIT;
	rl_post(preload_callout, (void *)(uintptr_t)objc_retain(self));   /* "loaded": the 3.x notification */
	return self;
}

id mpc_m_init(id self, SEL _cmd) { return mpc_m_init_with_url(self, _cmd, 0); }

void mpc_m_dealloc(id self, SEL _cmd)
{
	mpc_state *s = MPC(self);
	if (s) {
		id url = s->url, view = s->view, bg = s->background;
		s->url = s->view = s->background = 0;
		objc_release(url);
		objc_release(view);
		objc_release(bg);
	}
	SUPER("MPMoviePlayerController", self, _cmd);   /* frees the state */
}

id mpc_m_content_url(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	return s ? s->url : 0;
}

void mpc_m_set_content_url(id self, SEL _cmd, id url)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	if (s)
		set_url(s, url);
}

void mpc_m_play(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	if (!s || s->state == STATE_PLAYING)
		return;
	s->state = STATE_PLAYING;
	s->started = 1;
	char key[96];
	snprintf(key, sizeof(key), "mp-play-%s", s->name);
	objc_warn_once(key, "mediaplayer: %s skipped", s->name);
	queue_finish(self, s, s->url ? FINISH_PLAYBACK_ENDED : FINISH_PLAYBACK_ERROR);
}

void mpc_m_pause(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	if (s && s->state == STATE_PLAYING)
		s->state = STATE_PAUSED;
}

/* a queued finish notification stays: the movie ended at -play */
void mpc_m_stop(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	if (s) {
		s->state = STATE_STOPPED;
		s->current_time = 0;
	}
}

void mpc_m_prepare(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	if (s)
		s->prepared = 1;
}

signed char mpc_m_is_prepared(id self, SEL _cmd) { (void)_cmd; return MPC(self) ? 1 : 0; }

int mpc_m_playback_state(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	return s ? s->state : STATE_STOPPED;
}

unsigned int mpc_m_load_state(id self, SEL _cmd) { (void)_cmd; return MPC(self) ? LOAD_PLAYABLE | LOAD_PLAYTHROUGH_OK : 0; }

/* the player's view (and backgroundView): a black screen-sized UIView */
id mpc_m_view(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	if (!s)
		return 0;
	if (!s->view) {
		CGRect r = { { 0, 0 }, { 0, 0 } };
		id screen = MSG(CLS("UIScreen"), S("mainScreen"));
		if (screen)
			MSG_STRET(&r, screen, S("bounds"));
		id v = MSG(MSG(CLS("UIView"), S("alloc")), S("initWithFrame:"), W_RECT(r));
		if (v)
			MSG(v, S("setBackgroundColor:"), MSG(CLS("UIColor"), S("blackColor")));
		s->view = v;                /* owned: the +1 of alloc */
	}
	return s->view;
}

#define MPC_INT(get, set, field) \
	int get(id self, SEL _cmd) \
	{ \
		(void)_cmd; \
		mpc_state *s = MPC(self); \
		return s ? s->field : 0; \
	} \
	void set(id self, SEL _cmd, int v) \
	{ \
		(void)_cmd; \
		mpc_state *s = MPC(self); \
		if (s) \
			s->field = v; \
	}

#define MPC_BOOL(get, set, field) \
	signed char get(id self, SEL _cmd) \
	{ \
		(void)_cmd; \
		mpc_state *s = MPC(self); \
		return s ? s->field : 0; \
	} \
	void set(id self, SEL _cmd, signed char v) \
	{ \
		(void)_cmd; \
		mpc_state *s = MPC(self); \
		if (s) \
			s->field = v != 0; \
	}

#define MPC_TIME(get, set, field) \
	double get(id self, SEL _cmd) \
	{ \
		(void)_cmd; \
		mpc_state *s = MPC(self); \
		return s ? s->field : 0; \
	} \
	void set(id self, SEL _cmd, double v) \
	{ \
		(void)_cmd; \
		mpc_state *s = MPC(self); \
		if (s) \
			s->field = v; \
	}

MPC_INT(mpc_m_control_style, mpc_m_set_control_style, control_style)
MPC_INT(mpc_m_scaling_mode, mpc_m_set_scaling_mode, scaling_mode)
MPC_INT(mpc_m_movie_control_mode, mpc_m_set_movie_control_mode, movie_control_mode)
MPC_INT(mpc_m_repeat_mode, mpc_m_set_repeat_mode, repeat_mode)
MPC_BOOL(mpc_m_should_autoplay, mpc_m_set_should_autoplay, autoplay)
MPC_BOOL(mpc_m_is_fullscreen, mpc_m_set_fullscreen, fullscreen)
MPC_BOOL(mpc_m_use_app_session, mpc_m_set_use_app_session, app_session)
MPC_TIME(mpc_m_current_time, mpc_m_set_current_time, current_time)
MPC_TIME(mpc_m_initial_time, mpc_m_set_initial_time, initial_time)

void mpc_m_set_fullscreen_animated(id self, SEL _cmd, signed char on, signed char animated)
{
	(void)animated;
	mpc_m_set_fullscreen(self, _cmd, on);
}

id mpc_m_background_color(id self, SEL _cmd)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	return s ? s->background : 0;
}

void mpc_m_set_background_color(id self, SEL _cmd, id color)
{
	(void)_cmd;
	mpc_state *s = MPC(self);
	if (!s)
		return;
	id old = s->background;
	s->background = objc_retain(color);
	objc_release(old);
}

/* unknown until a movie would be loaded */
double mpc_m_duration(id self, SEL _cmd) { (void)self; (void)_cmd; return 0; }

/* ---- MPMoviePlayerViewController (side table) --------------------------------------- */

typedef struct mpvc_entry {
	struct mpvc_entry *next;
	id vc;                      /* the controller (not retained: the entry dies with it) */
	id player;                  /* retained MPMoviePlayerController */
	id presenter;               /* the controller that presented it (not retained) */
	int presented;              /* the presentation holds a retain on vc */
} mpvc_entry;

static mpvc_entry *entries;

static mpvc_entry *find_entry(id vc)
{
	for (mpvc_entry *e = entries; e; e = e->next)
		if (e->vc == vc)
			return e;
	return NULL;
}

static void drop_presentation(mpvc_entry *e)
{
	id vc = e->vc;
	e->presented = 0;
	e->presenter = 0;
	objc_release(vc);               /* may free vc, and e with it */
}

/* the movie of a presented controller finished: it dismisses itself */
static void mpvc_finished(id vc)
{
	mpvc_entry *e = find_entry(vc);
	if (e && e->presented)
		drop_presentation(e);
}

/* shouldAutoplay: the pass after the controller's creation */
static void autoplay_callout(void *arg)
{
	id player = (id)(uintptr_t)arg;
	mpc_state *s = MPC(player);
	if (s && s->autoplay && !s->started)
		MSG(player, S("play"));
	objc_release(player);
}

id mpvc_m_init_with_url(id self, SEL _cmd, id url)
{
	(void)_cmd;
	self = SUPER("MPMoviePlayerViewController", self, S("init"));
	if (!self)
		return 0;
	mpvc_entry *e = find_entry(self);
	if (!e) {
		e = calloc(1, sizeof(*e));
		if (!e)
			return self;            /* a controller without a movie */
		e->vc = self;
		e->next = entries;
		entries = e;
	}
	id old = e->player;
	e->player = MSG(MSG(CLS("MPMoviePlayerController"), S("alloc")), S("initWithContentURL:"), url);   /* +1 */
	if (old) {
		mpc_state *os = MPC(old);
		if (os)
			os->owner = 0;
		objc_release(old);
	}
	mpc_state *s = MPC(e->player);
	if (s) {
		s->owner = self;
		rl_post(autoplay_callout, (void *)(uintptr_t)objc_retain(e->player));
	}
	return self;
}

id mpvc_m_movie_player(id self, SEL _cmd)
{
	(void)_cmd;
	mpvc_entry *e = find_entry(self);
	return e ? e->player : 0;
}

signed char mpvc_m_should_rotate(id self, SEL _cmd, int orientation)
{
	(void)self;
	(void)_cmd;
	return orientation == ORIENTATION_LANDSCAPE_RIGHT || orientation == ORIENTATION_LANDSCAPE_LEFT;
}

void mpvc_m_dealloc(id self, SEL _cmd)
{
	for (mpvc_entry **pp = &entries; *pp; pp = &(*pp)->next)
		if ((*pp)->vc == self) {
			mpvc_entry *e = *pp;
			*pp = e->next;
			mpc_state *s = MPC(e->player);
			if (s)
				s->owner = 0;
			objc_release(e->player);
			free(e);
			break;
		}
	SUPER("MPMoviePlayerViewController", self, _cmd);
}

/* ---- UIViewController (MPMoviePlayerViewController) ---------------------------------- */

void mpvc_m_present(id self, SEL _cmd, id vc)
{
	(void)_cmd;
	mpvc_entry *e = vc ? find_entry(vc) : NULL;
	if (!e) {
		objc_warn_once("mp-present-other", "mediaplayer: presentMoviePlayerViewControllerAnimated: %s not a movie player",
		               object_class_name(vc));
		return;
	}
	if (!e->presented) {
		e->presented = 1;
		e->presenter = self;
		objc_retain(vc);            /* the presentation keeps it, as UIKit does */
	}
	objc_warn_once("mp-present", "mediaplayer: %s presents %s: skipped",
	               object_class_name(self), object_class_name(vc));
	mpc_state *s = MPC(e->player);
	if (s && s->autoplay && s->state != STATE_PLAYING)
		MSG(e->player, S("play"));
}

/* dismisses the movie self presented (or self, when it is the movie controller) */
void mpvc_m_dismiss(id self, SEL _cmd)
{
	(void)_cmd;
	for (;;) {
		mpvc_entry *e = entries;
		while (e && !(e->presented && (e->presenter == self || e->vc == self)))
			e = e->next;
		if (!e)
			break;
		if (e->player)
			MSG(e->player, S("stop"));
		drop_presentation(e);       /* rescan: the list may have changed */
	}
}
