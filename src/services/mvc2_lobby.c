/* Online Versus lobby UI (Create/Join room, P2P / Server Relay, live ping). */
#include <psp2/ctrl.h>
#include <kubridge.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "foundation/runloop.h"
#include "font.h"
#include "gfx.h"
#include "imports.h"
#include "input.h"
#include "log.h"
#include "netplay.h"
#include "services.h"

#ifndef MVC2_VERSION
#define MVC2_VERSION "?"
#endif

void overlay_draw_with(void (*draw)(void));   /* uikit/alert.c: the GL state saved around draw */

enum { L_CLOSED, L_MESSAGE, L_SERVER, L_MENU, L_MODE, L_HOST, L_BROWSE, L_CONNECT };

#define INPUT_DELAY_MS 300.0
#define LIST_EVERY_MS 2500.0
#define CONNECT_MS 15000.0         /* reaching the other console and agreeing the delay */
#define NET_CODE "2"               /* caps "nc": the link's protocol (2: the input delay agreed) */
#define ROOM_ROWS 4                /* rooms shown at once, then BACK */
#define NAME_SHOWN 16              /* characters of a label on a pill */

typedef struct {
	float x, y, w, h;
} box;

static struct {
	int screen, back;           /* back: the screen OK goes to (L_CLOSED: the lobby closes) */
	void (*done)(int ok, void *arg);
	void *arg;
	int focus;                  /* a row of the screen */
	int sel, top;               /* JOIN A ROOM: the room chosen (nrooms: BACK), the first shown */
	char msg[400];
	double t_screen, t_list;
	uint32_t err_seen;
	np_status st;
	char caps[NP_CAPS_MAX + 1];
	int ui;                     /* 1: the game's pictures; -1: the plain box; 0: not tried yet */
	int show_ping;              /* conf.ini netping (default 1): the round trips over the game */
} L;

int lobby_overlay_active(void) { return L.screen != L_CLOSED; }

/* ---- the settings ---------------------------------------------------------------------- */

static const char *speed_label(const char *v)
{
	if (!v || !*v || !strcasecmp(v, "free") || !strcasecmp(v, "game"))
		return "FREE";
	if (!strcasecmp(v, "ios") || !strcasecmp(v, "smooth"))
		return "IOS";
	if (!strcasecmp(v, "normal"))
		return "NORMAL";
	if (!strcasecmp(v, "turbo1") || !strcasecmp(v, "turbo"))
		return "TURBO";
	if (!strcasecmp(v, "turbo2"))
		return "TURBO 2";
	return v;
}

static void make_caps(char *out, int size)
{
	const char *ms = svc_option_text("matchspeed");
	snprintf(out, size, "v=%s;fs=%d;ms=%s;su=%d;nc=%s", MVC2_VERSION, svc_switch_file("fullspeed") ? 1 : 0,
	         ms && *ms ? ms : "-", svc_switch_file("nounlock") ? 0 : 1, NET_CODE);
}

static void cap_get(const char *caps, const char *key, char *v, int size)
{
	size_t k = strlen(key);
	for (const char *p = caps; p && *p;) {
		const char *end = strchr(p, ';');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		if (n > k && !strncmp(p, key, k) && p[k] == '=') {
			snprintf(v, size, "%.*s", (int)(n - k - 1), p + k + 1);
			return;
		}
		p = end ? end + 1 : NULL;
	}
	snprintf(v, size, "?");
}

/* a setting's value as it may be shown: digits, '.' and '-' only (settings
 * hold no other), so another console's caps can put no words on screen */
static void shown_value(char *v)
{
	int o = 0;
	for (int i = 0; v[i] && o < 10; i++)
		if ((v[i] >= '0' && v[i] <= '9') || v[i] == '.' || v[i] == '-')
			v[o++] = v[i];
	v[o] = 0;
	if (!o)
		snprintf(v, 2, "?");
}

/* the settings that differ, for the player ("FULL SPEED OFF (yours ON)"; the
 * description font has no comma); empty when none */
static void caps_diff(const char *mine, const char *theirs, char *out, int size)
{
	static const struct { const char *key, *label; } K[] = {
		{ "v", "VERSION" }, { "fs", "FULL SPEED" }, { "ms", "MATCH SPEED" }, { "su", "SECRET FACTOR" },
		{ "nc", "NET CODE" },
	};
	int o = 0;
	out[0] = 0;
	for (unsigned i = 0; i < sizeof(K) / sizeof(K[0]) && o < size; i++) {
		char a[24], b[24];
		cap_get(mine, K[i].key, a, sizeof(a));
		cap_get(theirs, K[i].key, b, sizeof(b));
		if (!strcmp(a, b))
			continue;
		if (!strcmp(K[i].key, "fs") || !strcmp(K[i].key, "su")) {
			int su = !strcmp(K[i].key, "su");
			const char *on = su ? "UNLOCKED" : "ON", *off = su ? "LOCKED" : "OFF";
			snprintf(a, sizeof(a), "%s", strcmp(a, "1") ? off : on);
			snprintf(b, sizeof(b), "%s", strcmp(b, "1") ? off : on);
		} else {
			shown_value(a);
			shown_value(b);
		}
		o += snprintf(out + o, size - o, "%s%s %s (yours %s)", o ? " / " : "", K[i].label, b, a);
	}
}

static int compatible(const char *theirs)
{
	char d[160];
	caps_diff(L.caps, theirs, d, sizeof(d));
	return !d[0];
}

/* ---- screens ------------------------------------------------------------------------------ */

static void go(int screen)
{
	L.screen = screen;
	L.focus = 0;
	L.sel = L.top = 0;
	L.t_screen = rl_now();
}

static void message(const char *text, int back)
{
	snprintf(L.msg, sizeof(L.msg), "%s", text);
	L.back = back;
	go(L_MESSAGE);
	tlog("lobby: %s", text);
}

static void finish(int ok)
{
	if (!ok)
		np_lobby_stop();
	L.screen = L_CLOSED;
	tlog("lobby: closed (%s)", ok ? "linked" : "left");
	void (*done)(int, void *) = L.done;
	L.done = NULL;
	if (done)
		done(ok, L.arg);
}

void mvc2_lobby_close(void)
{
	if (L.screen != L_CLOSED) {
		np_lobby_stop();
		L.screen = L_CLOSED;
		L.done = NULL;
		tlog("lobby: closed by game");
	}
}

void mvc2_lobby_open(void (*done)(int ok, void *arg), void *arg)
{
	L.done = done;
	L.arg = arg;
	L.show_ping = svc_option_int("netping", 1) != 0;
	memset(&L.st, 0, sizeof(L.st));
	L.st.ping_ms = L.st.srv_ping_ms = L.st.online = -1;
	int fps60 = svc_switch_file("60fps");
	const char *speed = speed_label(svc_option_text("gamespeed"));
	if (!fps60 || strcmp(speed, "IOS")) {
		char m[400];
		snprintf(m, sizeof(m),
		         "Online versus can't be played with these settings.\nIt needs FRAME RATE 60 FPS and GAME SPEED IOS.\n"
		         "Now: FRAME RATE %s and GAME SPEED %s.\nTo change them hold SELECT while the game starts.",
		         fps60 ? "60 FPS" : "20 FPS", speed);
		message(m, L_CLOSED);
		return;
	}
	make_caps(L.caps, sizeof(L.caps));
	np_lobby_start(L.caps);
	np_status_get(&L.st);
	L.err_seen = L.st.err_serial;
	tlog("lobby: open (%s)", L.caps);
	go(L_SERVER);
}

/* ---- the input delay ------------------------------------------------------------------------
 *
 * The game's net code (FUN_00247b34) sends, each frame, the pad of the frame
 * `lead` frames ahead of the one it plays, and plays a frame only once both
 * consoles' pads for it are there. The lead is 1 in two places (7 after a
 * resume): FUN_00246bec, the session's start, sets now_send_frame
 * (0xb5495ac) to it and fills the frames before it with empty pads in the
 * 8-frame rings; FUN_00248dd8 (set_send_data, from the pad code FUN_0020ec30
 * each frame) stores the console's pad for now_frame + lead. With a lead of 1
 * a pad has one frame to cross: the game ran 2 frames per round trip, 10 a
 * second at 190 ms. Both consoles write the lead they agreed (netplay.c) into
 * both `movs` before the game is told it is connected; the two must be the
 * same. */
static const struct {
	uint32_t at;          /* the `movs rN, #1`: its first byte is the lead */
	const char *after;    /* the 12 bytes after that byte */
} delay_sites[] = {
	{ 0x246d42, "20002a18bf07204ff0000b4f" },   /* FUN_00246bec: movs r0, #1 */
	{ 0x248e00, "21002a18bf07210c18a4f580" },   /* FUN_00248dd8: movs r1, #1 */
};

static void set_input_delay(int k)
{
	enum { N_SITES = sizeof(delay_sites) / sizeof(delay_sites[0]) };
	for (int i = 0; i < N_SITES; i++) {
		const uint8_t *at = (const uint8_t *)(uintptr_t)svc_rt(delay_sites[i].at);
		if (!svc_code_matches(delay_sites[i].at + 1, delay_sites[i].after) || *at < 1 || *at > 7) {
			tlog("lobby: 0x%x mismatch: input delay unchanged", (unsigned)delay_sites[i].at);
			return;
		}
	}
	uint8_t v = (uint8_t)k;
	for (int i = 0; i < N_SITES; i++) {
		uint8_t *at = (uint8_t *)(uintptr_t)svc_rt(delay_sites[i].at);
		if (*at != v) {
			kuKernelCpuUnrestrictedMemcpy(at, &v, 1);
			kuKernelFlushCaches(at, 2);
		}
	}
	tlog("lobby: input delay %d frame(s), %d ms", k, k * 1000 / 60);
}

/* the network's news, once a frame */
static void follow(double t)
{
	const np_status *s = &L.st;
	int new_err = s->err_serial != L.err_seen;
	L.err_seen = s->err_serial;
	if (s->state == NP_FAILED && L.screen != L_MESSAGE) {
		message(s->err[0] ? s->err : "The network failed.", L_CLOSED);
		return;
	}
	switch (L.screen) {
	case L_SERVER:
		if (s->state == NP_LOBBY)
			go(L_MENU);
		break;
	case L_HOST:
		if (s->state == NP_PUNCHING || s->state == NP_LINKED)
			go(L_CONNECT);
		else if (new_err)
			message(s->err, L_MENU);
		break;
	case L_BROWSE:
		if (s->state == NP_PUNCHING || s->state == NP_LINKED)
			go(L_CONNECT);
		else if (new_err)
			message(s->err, L_BROWSE);
		else if (s->state == NP_LOBBY && t - L.t_list >= LIST_EVERY_MS) {
			np_lobby_list();
			L.t_list = t;
		}
		break;
	case L_CONNECT:
		if (s->state == NP_LINKED) {
			char d[200];
			caps_diff(L.caps, s->peer_caps, d, sizeof(d));
			if (d[0]) {
				char m[300];
				snprintf(m, sizeof(m), "The %s has other settings: %s. Both players need the same ones.", s->peer_name, d);
				np_lobby_leave();
				message(m, L_MENU);
			} else if (s->delay > 0) {
				set_input_delay(s->delay);
				finish(1);
			} else if (t - L.t_screen >= CONNECT_MS) {
				np_lobby_leave();
				message("The other PS Vita did not answer.", L_MENU);
			}
		} else if (s->state == NP_PEER_GONE || s->state == NP_LOBBY) {
			np_lobby_leave();
			message(s->err[0] ? s->err : "The other player left.", L_MENU);
		}
		break;
	}
}

/* ---- the rows of a screen --------------------------------------------------------------- */

enum { A_NONE, A_CREATE, A_JOIN, A_BACK, A_CLOSE, A_CANCEL, A_ROOM, A_OK, A_P2P, A_RELAY };

typedef struct {
	char label[NP_NAME_MAX + 1], val[NP_NAME_MAX + 1];
	uint32_t top, bottom;     /* the label's colours, as the game's option rows */
	int narrow, action, room;
} lrow;

static lrow R[ROOM_ROWS + 2];
static int NR;

#define C_BLUE 0xbef0ffffu, 0x46aaffffu
#define C_YELLOW 0xfffa8cffu, 0xffbe1effu
#define C_PURPLE 0xd2c8ffffu, 0x8c78ffffu
#define C_RED 0xff7c70ffu, 0xe61414ffu
#define C_PINK 0xffb4f0ffu, 0xf050c8ffu
#define C_GREY 0xc8ccd8ffu, 0x8a90a8ffu

static void add_row(const char *label, const char *val, uint32_t top, uint32_t bottom, int narrow, int action, int room)
{
	lrow *r = &R[NR++];
	snprintf(r->label, sizeof(r->label), "%.*s", NAME_SHOWN, label);
	snprintf(r->val, sizeof(r->val), "%.*s", NAME_SHOWN, val ? val : "");
	r->top = top;
	r->bottom = bottom;
	r->narrow = narrow;
	r->action = action;
	r->room = room;
}

static void build_rows(void)
{
	const np_status *s = &L.st;
	NR = 0;
	switch (L.screen) {
	case L_MESSAGE:
		add_row("OK", NULL, C_RED, 1, A_OK, -1);
		break;
	case L_SERVER:
		add_row("LOBBY", s->official ? "OFFICIAL SERVER" : "CUSTOM SERVER", C_BLUE, 0, A_NONE, -1);
		add_row("BACK", NULL, C_PURPLE, 1, A_BACK, -1);
		break;
	case L_MENU:
		add_row("CREATE A ROOM", NULL, C_BLUE, 0, A_CREATE, -1);
		add_row("JOIN A ROOM", NULL, C_YELLOW, 0, A_JOIN, -1);
		add_row("BACK", NULL, C_PURPLE, 1, A_BACK, -1);
		break;
	case L_MODE:
		add_row("PEER TO PEER", NULL, C_BLUE, 0, A_P2P, -1);
		add_row("SERVER RELAY", NULL, C_YELLOW, 0, A_RELAY, -1);
		add_row("BACK", NULL, C_PURPLE, 1, A_BACK, -1);
		break;
	case L_HOST: {
		char room[16];
		if (s->room_num > 0)
			snprintf(room, sizeof(room), "ROOM %d", s->room_num);
		else
			snprintf(room, sizeof(room), "YOUR ROOM");
		add_row(room, "HOST", C_YELLOW, 0, A_NONE, -1);
		add_row("CLOSE THE ROOM", NULL, C_RED, 0, A_CLOSE, -1);
		break;
	}
	case L_BROWSE:
		if (L.sel > s->nrooms)   /* the list got shorter */
			L.sel = s->nrooms;
		if (L.top > (s->nrooms > ROOM_ROWS ? s->nrooms - ROOM_ROWS : 0))
			L.top = s->nrooms > ROOM_ROWS ? s->nrooms - ROOM_ROWS : 0;
		if (L.sel < s->nrooms && L.sel < L.top)
			L.top = L.sel;
		if (s->state != NP_JOINING)
			for (int i = L.top; i < s->nrooms && i < L.top + ROOM_ROWS; i++) {
				const np_room *r = &s->rooms[i];
				int ok = compatible(r->caps);
				char room[16];
				snprintf(room, sizeof(room), "ROOM %d", r->num);
				add_row(room, !ok ? "OTHER SETTINGS" : r->relay == 1 ? "SERVER RELAY" : r->relay == 0 ? "PEER TO PEER" : "JOIN",
				        ok ? 0xfffa8cffu : 0xc8ccd8ffu, ok ? 0xffbe1effu : 0x8a90a8ffu, 0, A_ROOM, i);
			}
		add_row("BACK", NULL, C_PURPLE, 1, A_BACK, -1);
		break;
	case L_CONNECT:
		add_row("RIVAL", s->role ? "HOST" : "GUEST", C_PINK, 0, A_NONE, -1);
		add_row("CANCEL", NULL, C_PURPLE, 1, A_CANCEL, -1);
		break;
	}
	/* the cursor: JOIN A ROOM's follows the chosen room, the others skip rows that are no choice */
	if (L.screen == L_BROWSE) {
		L.focus = NR - 1;
		for (int i = 0; i < NR; i++)
			if (R[i].action == A_ROOM && R[i].room == L.sel)
				L.focus = i;
	} else {
		if (L.focus >= NR)
			L.focus = NR - 1;
		for (int k = 0; k < NR && R[L.focus].action == A_NONE; k++)
			L.focus = (L.focus + 1) % NR;
	}
}

/* the cursor one choice up (-1) or down (1) */
static void move(int d)
{
	if (L.screen == L_BROWSE) {
		int n = L.st.state == NP_JOINING ? 0 : L.st.nrooms;   /* the rooms, then BACK (n) */
		L.sel = (L.sel + d + n + 1) % (n + 1);
		if (L.sel < n) {
			if (L.sel < L.top)
				L.top = L.sel;
			if (L.sel >= L.top + ROOM_ROWS)
				L.top = L.sel - ROOM_ROWS + 1;
		}
		return;
	}
	for (int k = 0; k < NR; k++) {
		L.focus = (L.focus + d + NR) % NR;
		if (R[L.focus].action != A_NONE)
			break;
	}
}

/* ---- the words ------------------------------------------------------------------------------- */

/* text and 0-3 dots, moving */
static void dots(char *out, int size, const char *text)
{
	int k = (int)(rl_now() / 400.0) % 4;
	snprintf(out, size, "%s%.*s", text, k, "...");
}

/* the instruction at the top right: only the 29 letters of the game's
 * instruction font (mvc2_setup_fonts.h; no f, j, q, v, x, few capitals) */
static const char *instruction(void)
{
	switch (L.screen) {
	case L_MESSAGE: return "";   /* the message says it */
	case L_SERVER: return "Connecting.";
	case L_MENU: return "Create a room or pick one.";
	case L_MODE: return "Choose how to connect.";
	case L_HOST: return "Stay here until someone comes.";
	case L_BROWSE: return "Choose a room to play in.";
	case L_CONNECT: return "Connecting to the other player.";
	}
	return "";
}

/* a round trip: "82 ms", or "-" while unknown */
static void ms_text(char *out, int size, int ms)
{
	if (ms < 0)
		snprintf(out, size, "-");
	else
		snprintf(out, size, "%d ms", ms);
}

/* the round trips, at the top right: the lobby server's, the players online
 * (the server's count: who used the lobby in the last 5 minutes), and the
 * other player's once the consoles are linked */
static int ping_lines(char lines[3][48])
{
	const np_status *s = &L.st;
	int n = 0;
	char v[16];
	if (s->srv_ping_ms >= 0) {
		ms_text(v, sizeof(v), s->srv_ping_ms);
		snprintf(lines[n++], 48, "Server ping: %s", v);
	}
	if (s->online >= 0)
		snprintf(lines[n++], 48, "Players online: %d", s->online);
	if (L.screen == L_CONNECT && s->ping_ms >= 0) {
		ms_text(v, sizeof(v), s->ping_ms);
		snprintf(lines[n++], 48, "Rival ping: %s", v);
	}
	return n;
}

/* the description box's two lines (the description font has no comma) */
static void describe(char *a, int na, char *b, int nb)
{
	const np_status *s = &L.st;
	char who[160];
	if (s->official || !s->server[0])
		snprintf(who, sizeof(who), "Lobby: the official server");   /* its address is not shown */
	else
		snprintf(who, sizeof(who), "Lobby: custom server %s", s->server);
	a[0] = b[0] = 0;
	switch (L.screen) {
	case L_SERVER:
		dots(a, na, "Connecting to the lobby server");
		snprintf(b, nb, "%s", who);
		break;
	case L_MENU: {
		static const char *const what[3] = { "Open a room and wait for a Guest. You play as the Host.",
			                                 "See the open rooms and join one as the Guest.", "Back to the main menu." };
		snprintf(a, na, "%s", what[L.focus < 3 ? L.focus : 2]);
		snprintf(b, nb, "%s", who);
		break;
	}
	case L_MODE: {
		/* what each mode does, for the Host who picks it */
		static const char *const what[3][2] = {
			{ "The two PS Vitas connect directly: the lowest ping.",
			  "If a router blocks that the game goes through the server instead." },
			{ "Everything goes through the lobby server: it works with any router.",
			  "The ping is higher." },
			{ "Back to CREATE A ROOM and JOIN A ROOM.", NULL },
		};
		int k = L.focus < 3 ? L.focus : 2;
		snprintf(a, na, "%s", what[k][0]);
		snprintf(b, nb, "%s", what[k][1] ? what[k][1] : who);
		break;
	}
	case L_HOST:
		if (s->room_num > 0)
			snprintf(a, na, "You are the Host of Room %d. A Guest who joins it plays against you.", s->room_num);
		else
			snprintf(a, na, "You are the Host. A Guest who joins your room plays against you.");
		dots(b, nb, s->room_relay ? "Server relay room. Waiting for a Guest" : "Peer to peer room. Waiting for a Guest");
		break;
	case L_BROWSE:
		if (s->state == NP_JOINING) {
			char t[96];
			if (L.sel < s->nrooms)
				snprintf(t, sizeof(t), "Joining Room %d", s->rooms[L.sel].num);
			else
				snprintf(t, sizeof(t), "Joining the room");
			dots(a, na, t);
		} else if (!s->nrooms) {
			dots(a, na, "No rooms are open yet. Looking");
			snprintf(b, nb, "A Host can open one. Or go back and create yours.");
		} else if (L.sel < s->nrooms) {
			const np_room *r = &s->rooms[L.sel];
			char d[160];
			caps_diff(L.caps, r->caps, d, sizeof(d));
			if (d[0]) {
				snprintf(a, na, "Room %d has other settings:", r->num);
				snprintf(b, nb, "%s", d);
			} else {
				snprintf(a, na, "Join Room %d as the Guest.", r->num);
				snprintf(b, nb, "%s", r->relay == 1 ? "Server relay: everything goes through the lobby server."
				                      : r->relay == 0 ? "Peer to peer: the two PS Vitas connect directly." : who);
			}
		} else
			snprintf(a, na, "Back to CREATE A ROOM and JOIN A ROOM.");
		break;
	case L_CONNECT: {
		char t[96];
		snprintf(t, sizeof(t), "%s the %s", s->state == NP_LINKED ? "Measuring the connection to" : "Connecting to",
		         s->peer_name[0] ? s->peer_name : "other player");
		dots(a, na, t);
		if (s->ping_ms >= 0)
			snprintf(b, nb, "Round trip %d ms%s.", s->ping_ms, s->relay ? " through the lobby server" : "");
		else
			snprintf(b, nb, "Straight to the other PS Vita or through the lobby server.");
		break;
	}
	}
}

/* the message's lines, wrapped to max_w by `width`; a '\n' ends a line */
static int wrap(const char *text, float (*width)(const char *), float max_w, char lines[][112], int max_lines)
{
	int n = 0;
	const char *p = text;
	while (*p && n < max_lines) {
		const char *best = NULL, *q = p;
		char line[112];
		for (;;) {
			const char *sp = q + strcspn(q, " \n");
			int len = (int)(sp - p);
			if (len >= (int)sizeof(line))
				break;
			memcpy(line, p, len);
			line[len] = 0;
			if (best && width(line) > max_w)
				break;
			best = sp;
			if (*sp != ' ')
				break;   /* the end, or a line break */
			q = sp + 1;
		}
		if (!best)
			best = p + (strlen(p) < sizeof(line) - 1 ? strlen(p) : sizeof(line) - 1);
		int len = (int)(best - p);
		memcpy(lines[n], p, len);
		lines[n][len] = 0;
		n++;
		p = best;
		if (*p == '\n')
			p++;
		while (*p == ' ')
			p++;
	}
	return n;
}

/* ---- the game's look (mvc2_setup.c's pieces), in screen pixels ----------------------------- */

static box nbox(int i)
{
	if (L.screen == L_MESSAGE)
		return (box){ 360, 372, 240, 46 };
	return (box){ 300 - i * 18.0f, 124 + i * 54.0f, R[i].narrow ? 240.0f : 620.0f, 46 };
}

static float d_width(const char *s) { return ui_text_width(UI_FONT_D, s, 0.9f); }

static void hints(void)
{
	struct { int cell; uint32_t color; const char *what; } h[3];
	int n = 0;
	h[n++] = (typeof(h[0])){ 13, 0x6e96ffffu, L.screen == L_MESSAGE ? "OK" : "Choose" };
	if (L.screen != L_MESSAGE)
		h[n++] = (typeof(h[0])){ 10, 0xff5060ffu, "Back" };
	if (L.screen == L_BROWSE)
		h[n++] = (typeof(h[0])){ 11, 0x40c896ffu, "Refresh" };
	float x = 936;
	for (int i = n - 1; i >= 0; i--) {
		x -= 30 + ui_text_width(UI_FONT_D, h[i].what, 0.8f);
		ui_hint(x, 428, h[i].cell, h[i].color, h[i].what);
		x -= 26;
	}
}

static void draw_native(void)
{
	ui_tick();
	ui_background();
	ui_badge("ONLINE", "VERSUS");
	ui_instruction(instruction());
	char pl[3][48];
	int np = ping_lines(pl);
	for (int i = 0; i < np; i++)
		ui_text(UI_FONT_D, pl[i], 944, 66 + i * 24.0f, 0.8f, 0xffffffff, 0xdce6ffffu, UI_RIGHT);
	if (L.screen == L_MESSAGE) {
		char lines[7][112];
		int n = wrap(L.msg, d_width, 660, lines, 7);
		float h = 36 + n * 30.0f, y = 342 - h;
		ui_panel(130, y, 700, h);
		for (int i = 0; i < n; i++)
			ui_text(UI_FONT_D, lines[i], 480, y + 16 + i * 30, 0.9f, 0xffffffff, 0xdce6ffffu, UI_CENTER);
	}
	for (int i = 0; i < NR; i++) {
		box b = nbox(i);
		int lit = i == L.focus && R[i].action != A_NONE;
		ui_row(b.x, b.y, b.w, b.h, lit, R[i].label, R[i].top, R[i].bottom, R[i].val[0] ? R[i].val : NULL, 1.2f);
	}
	if (L.screen != L_MESSAGE) {
		char a[200], b[200];
		describe(a, sizeof(a), b, sizeof(b));
		ui_description(a[0] ? a : NULL, b[0] ? b : NULL);
	}
	hints();
}

/* ---- the plain box (system fonts), when the game's pictures are missing; dp units ------------ */

#define PX 86.0f
#define PY 30.0f
#define PW 361.0f
#define PH 260.0f
#define CX (PX + PW / 2)

static box pbox(int i)
{
	if (L.screen == L_MESSAGE)
		return (box){ CX - 60, PY + PH - 64, 120, 30 };
	return (box){ PX + 20, PY + 96 + i * 32.0f, PW - 40, 26 };
}

static float p_width(const char *s) { return font_width(s, 12.0f); }

static void draw_plain(void)
{
	float edge = UI_OX / UI_SCALE + 1;
	gfx_rect(-edge, -1, 533 + 2 * edge, 322, 0x000000a8u);
	gfx_rect(PX, PY, PW, PH, 0x0e1838f4u);
	gfx_rect(PX, PY, PW, 30, 0x1b2e6cffu);
	gfx_frame(PX, PY, PW, PH, 1.5f, 0x5c8cffffu);
	font_draw("ONLINE VERSUS", CX, PY + 6, 17.0f, 0xffd84affu, ALIGN_CENTER, PW - 20);
	char pl[3][48];
	int np = ping_lines(pl);
	for (int i = 0; i < np; i++)
		font_draw(pl[i], PX + PW - 6, PY + 3 + i * 12.0f, 9.0f, 0xa8b8e8ffu, ALIGN_RIGHT, 90);
	if (L.screen == L_MESSAGE) {
		char lines[7][112];
		int n = wrap(L.msg, p_width, PW - 36, lines, 7);
		for (int i = 0; i < n; i++)
			font_draw(lines[i], CX, PY + 44 + i * 18, 12.0f, 0xffffffffu, ALIGN_CENTER, PW - 30);
	} else {
		char a[200], b[200];
		describe(a, sizeof(a), b, sizeof(b));
		font_draw(a, CX, PY + 42, 11.0f, 0xffffffffu, ALIGN_CENTER, PW - 24);
		font_draw(b, CX, PY + 60, 10.0f, 0xa8b8e8ffu, ALIGN_CENTER, PW - 24);
	}
	for (int i = 0; i < NR; i++) {
		box r = pbox(i);
		int lit = i == L.focus && R[i].action != A_NONE;
		gfx_rect(r.x, r.y, r.w, r.h, lit ? 0x3462e0ffu : 0x1a2a58ffu);
		if (lit)
			gfx_frame(r.x, r.y, r.w, r.h, 1.5f, 0xffd84affu);
		if (R[i].val[0]) {
			font_draw(R[i].label, r.x + 10, r.y + 6, 12.0f, 0xffffffffu, ALIGN_LEFT, r.w * 0.55f);
			font_draw(R[i].val, r.x + r.w - 10, r.y + 7, 11.0f, 0xffd84affu, ALIGN_RIGHT, r.w * 0.4f);
		} else
			font_draw(R[i].label, r.x + r.w / 2, r.y + 6, 12.0f, 0xffffffffu, ALIGN_CENTER, r.w - 12);
	}
	font_draw(L.screen == L_BROWSE ? "CROSS  choose     CIRCLE  back     TRIANGLE  refresh" : "CROSS  choose     CIRCLE  back",
	          CX, PY + PH - 20, 10.5f, 0xa8b8e8ffu, ALIGN_CENTER, PW - 20);
}

static void draw(void)
{
	if (L.ui == 0) {
		L.ui = ui_open() == 0 ? 1 : -1;
		tlog("lobby: %s", L.ui > 0 ? "native ui" : "game pictures missing: plain ui");
	}
	build_rows();
	if (L.ui > 0)
		draw_native();
	else
		draw_plain();
}

/* ---- the round trips over the game, while the consoles are linked --------------------------
 * One line with the system font on a dark band, in dp: under the timer in a
 * match, else at the bottom (the character select's floor). conf.ini
 * netping=0 leaves it out. */
#define PS2_RUNNING 0x2d69bc   /* 1 while the PS2 game runs */
#define IN_MATCH 0x36b2004     /* 1 in a match (mvc2.c: SKIP_FIXED) */

static void draw_pings(void)
{
	int peer, srv;
	np_pings(&peer, &srv);
	char a[16], b[16], t[64];
	ms_text(a, sizeof(a), peer);
	ms_text(b, sizeof(b), srv);
	snprintf(t, sizeof(t), "Ping %s     Server %s", a, b);
	int match = *(volatile int32_t *)(uintptr_t)svc_rt(PS2_RUNNING) == 1
	    && *(volatile int32_t *)(uintptr_t)svc_rt(IN_MATCH) != 0;
	const float size = 9.0f, x = 533 / 2.0f, y = match ? 34.0f : 305.0f;
	float w = font_width(t, size);
	gfx_rect(x - w / 2 - 5, y - 1, w + 10, size + 3, 0x00000090u);
	font_draw(t, x, y, size, 0xffffffffu, ALIGN_CENTER, 0);
}

void lobby_overlay_draw(void)
{
	if (L.screen != L_CLOSED) {
		overlay_draw_with(draw);
		return;
	}
	if (L.ui > 0)
		ui_close();   /* the pictures go with the lobby */
	L.ui = 0;
	if (L.show_ping && np_link_state() == NP_LINKED)
		overlay_draw_with(draw_pings);
}

/* ---- VS MODE without the Bluetooth notice --------------------------------------------
 * VS MODE is the iOS layer's scene 11 (FUN_00230be8, once a frame). Its
 * sub-state 0 opens a notice ("Wireless play requires the use of Bluetooth...",
 * the string at 0x25c8eb); its OK (sub-state 1, FUN_002243d8 answering 1)
 * calls FUN_002284c0(2), makes the Bluetooth object (FUN_002491dc), calls
 * FUN_00245b6c and goes to sub-state 3, which starts the picker: the lobby. A
 * hook before the scene does what that OK does when sub-state 0 comes, so the
 * lobby opens at once and the notice is never drawn. */
#define P_PUSH8 "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush.w\t{r8, r10, r11}\n"
#define BTVS_SUB 0x3cf5fbc     /* the scene's sub-state */
#define BTVS_T0 0x3cf5fc0      /* its two counters, zeroed with each sub-state */
#define BTVS_T1 0x3cf5fc4
#define BTVS_LEAVE 0x3cf9e78   /* 1: the scene's leaving path, which runs first */

static uint32_t fn_2284c0, fn_2491dc, fn_245b6c;

static int notice_before(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)r;
	(void)user;
	volatile int32_t *sub = (volatile int32_t *)(uintptr_t)svc_rt(BTVS_SUB);
	if (*sub != 0 || *(volatile int32_t *)(uintptr_t)svc_rt(BTVS_LEAVE) == 1)
		return SVC_RUN;
	GUEST_CALL(fn_2284c0, 2);
	GUEST_CALL(fn_2491dc, 0);
	GUEST_CALL(fn_245b6c, 0);
	*sub = 3;
	*(volatile int32_t *)(uintptr_t)svc_rt(BTVS_T0) = 0;
	*(volatile int32_t *)(uintptr_t)svc_rt(BTVS_T1) = 0;
	tlog("lobby: VS MODE Bluetooth notice skipped");
	return SVC_RUN;
}

SVC_HOOK_CODE(h_230be8, P_PUSH8);
static svc_hook h_230be8 = {
	.addr = 0x230be8, .nreloc = 8, .name = "lobby:vsNotice", .before = notice_before,
	.entry = h_230be8_entry, .tramp_fn = h_230be8_tramp,
};

void mvc2_lobby_install(void)
{
	/* conf.ini gets its custom_server line (empty: the official server) when
	 * it has none, from an earlier build's "lobby" when that is set. The
	 * values read stay the old ones until the next start: netplay.c reads
	 * "lobby" too, so the server is the same now. */
	if (!svc_option_text("custom_server")) {
		static const char *const key[] = { "custom_server" };
		const char *old = svc_option_text("lobby");
		const char *val[] = { old ? old : "" };
		if (svc_conf_set(key, val, 1) == 0)
			tlog("lobby: conf.ini added custom_server=%s", val[0]);
	}
	if (!svc_code_matches(0x230be8, "f0b503af2de9000d2ded068b") || !svc_code_matches(0x2284c0, "4af25431c0f2483179440861") ||
	    !svc_code_matches(0x2491dc, "90b540f6323401afc0f63034") || !svc_code_matches(0x245b6c, "80b56f46e0f7e2fb012002f0")) {
		tlog("lobby: VS MODE mismatch: Bluetooth notice kept");
		return;
	}
	fn_2284c0 = svc_rt(0x2284c0) | 1;
	fn_2491dc = svc_rt(0x2491dc) | 1;
	fn_245b6c = svc_rt(0x245b6c) | 1;
	if (svc_hook_install(&h_230be8) == 0)
		tlog("lobby: VS MODE -> lobby");
}

/* ---- input ----------------------------------------------------------------------------- */

static int hit(box b, float x, float y) { return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h; }

static void act(int i)
{
	if (i < 0 || i >= NR)
		return;
	const np_status *s = &L.st;
	switch (R[i].action) {
	case A_CREATE:
		go(L_MODE);   /* first how the consoles connect */
		break;
	case A_P2P:
	case A_RELAY: {
		int relay = R[i].action == A_RELAY;
		tlog("lobby: create room (%s)", relay ? "relay" : "p2p");
		np_lobby_create(relay);
		go(L_HOST);
		break;
	}
	case A_JOIN:
		np_lobby_list();
		go(L_BROWSE);
		L.t_list = rl_now();
		break;
	case A_BACK:
		if (L.screen == L_BROWSE || L.screen == L_MODE)
			go(L_MENU);
		else
			finish(0);
		break;
	case A_CLOSE:
	case A_CANCEL:
		np_lobby_leave();
		go(L_MENU);
		break;
	case A_OK:
		if (L.back == L_CLOSED)
			finish(0);
		else {
			if (L.back == L_BROWSE) {
				np_lobby_list();
				L.t_list = rl_now();
			}
			go(L.back);
		}
		break;
	case A_ROOM: {
		int k = R[i].room;
		if (k < 0 || k >= s->nrooms)
			break;
		const np_room *r = &s->rooms[k];
		char d[200];
		caps_diff(L.caps, r->caps, d, sizeof(d));
		if (d[0]) {
			char m[300];
			snprintf(m, sizeof(m), "Room %d has other settings: %s. Both players need the same ones.", r->num, d);
			message(m, L_BROWSE);
		} else {
			tlog("lobby: joining room %d", r->num);
			np_lobby_join(r->id);
		}
		break;
	}
	}
}

/* CIRCLE: the screen's way back */
static void back(void)
{
	switch (L.screen) {
	case L_MESSAGE:
		act(0);
		break;
	case L_SERVER:
	case L_MENU:
		finish(0);
		break;
	case L_MODE:
		go(L_MENU);
		break;
	case L_HOST:
	case L_CONNECT:
		np_lobby_leave();
		go(L_MENU);
		break;
	case L_BROWSE:
		if (L.st.state != NP_JOINING)
			go(L_MENU);
		break;
	}
}

/* touch.c, once a frame while the lobby is open: the frame's buttons and the
 * touches that are not the game's */
void lobby_overlay_input(const input_state *in)
{
	if (L.screen == L_CLOSED)
		return;
	double t = rl_now();
	np_status_get(&L.st);
	follow(t);
	if (L.screen == L_CLOSED || t - L.t_screen < INPUT_DELAY_MS)
		return;
	build_rows();
	uint32_t pr = in->pressed;
	if (L.screen == L_BROWSE && L.st.state == NP_JOINING) {
		if (pr & SCE_CTRL_CIRCLE)
			back();
		return;
	}
	if (input_repeat(in, SCE_CTRL_UP))
		move(-1);
	else if (input_repeat(in, SCE_CTRL_DOWN))
		move(1);
	build_rows();
	if (pr & SCE_CTRL_CROSS)
		act(L.focus);
	else if (pr & SCE_CTRL_CIRCLE)
		back();
	else if ((pr & SCE_CTRL_TRIANGLE) && L.screen == L_BROWSE) {
		np_lobby_list();
		L.t_list = t;
	} else if (in->tap) {
		float x = in->tap_x, y = in->tap_y;
		if (L.ui <= 0) {
			x = gfx_px_to_dp_x(x);
			y = gfx_px_to_dp_y(y);
		}
		for (int i = 0; i < NR; i++)
			if (R[i].action != A_NONE && hit(L.ui > 0 ? nbox(i) : pbox(i), x, y)) {
				if (R[i].action == A_ROOM)
					L.sel = R[i].room;
				L.focus = i;
				act(i);
				break;
			}
	}
}
