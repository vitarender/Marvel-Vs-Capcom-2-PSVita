/* GameKit (GKSession / GKPeerPickerController) bridged to UDP online netplay. */
#include <psp2/kernel/threadmgr.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "foundation/runloop.h"
#include "log.h"
#include "netplay.h"
#include "objc.h"
#include "services.h"
#include "sys/hle_lock.h"

enum { GK_RELIABLE = 0 };                     /* GKSendDataMode */
enum { GK_CONNECTED = 2, GK_DISCONNECTED = 3 }; /* GKPeerConnectionState */
enum { GK_NEARBY = 1 << 1 };                  /* GKPeerPickerConnectionTypeNearby */

typedef struct {
	id session_id, display_name;   /* copies (owned) */
	int mode, available, told_gone;
	id delegate, handler;          /* not retained, as GameKit */
	uint32_t context;
	double timeout;
} gks_st;

typedef struct {
	id delegate;
	int visible;
	int closing;   /* the lobby closed: its callout is posted and will release */
	uint32_t mask;
} gkp_st;

static id link_session;            /* the session the link carries (not retained) */
static id peer_us, peer_them;      /* the peer IDs: immortal strings */

static void gks_free(void *p)
{
	gks_st *s = p;
	objc_release(s->session_id);
	objc_release(s->display_name);
	free(s);
}

static gks_st *SS(id self)
{
	gks_st *s = objc_state(self);
	if (!s) {
		s = calloc(1, sizeof(*s));
		s->timeout = 10.0;
		s->available = 1;
		objc_set_state(self, s, gks_free);
	}
	return s;
}

static gkp_st *PS(id self)
{
	gkp_st *p = objc_state(self);
	if (!p) {
		p = calloc(1, sizeof(*p));
		p->mask = GK_NEARBY;
		objc_set_state(self, p, free);
	}
	return p;
}

static id copy_obj(id o) { return o ? MSG(o, S("copy")) : 0; }

/* ---- delivery, once a frame on the main thread ------------------------------------- */

/* The game's Bluetooth object queues what it receives in 16 slots: its
 * -receiveDatamvsc2: (FUN_0024a3a0), in states 6, 7 and 0xb (the ivar whose
 * offset is at 0x2d3020), appends a message while the count (ivar at
 * 0x2d302c: the last slot taken, -1 when empty) is under 15, and drops it
 * otherwise; the PS2 thread takes one message at a time (FUN_00249768).
 * GameKit handed messages over as they came. The link hands over at once
 * what a lost packet held back, so a burst could overflow the slots: a
 * dropped message left both games waiting for each other until the game's
 * "send timeout" ("You have been disconnected.", on the internet, not on one
 * PC). So a message is handed over only while the slots have room; the rest
 * waits in the link (netplay.c stops acknowledging when its queue is full). */
static int game_room(id handler)
{
	uintptr_t h = (uintptr_t)handler;
	int32_t state = *(volatile int32_t *)(h + *(const int32_t *)(uintptr_t)svc_rt(0x2d3020));
	if (state != 6 && state != 7 && state != 0xb)
		return 1;
	int32_t last = *(volatile int32_t *)(h + *(const int32_t *)(uintptr_t)svc_rt(0x2d302c));
	return last < 12;   /* up to 13 queued: the PS2 thread only takes them away meanwhile */
}

/* The queue has no lock of its own: the main thread appends (writes the slot
 * past the count, then count + 1) while the PS2 thread takes the first
 * (FUN_00249768 moves every slot down one, then writes the count it last read
 * minus 1) or empties it (FUN_00249710). When both run at once, a message is
 * lost or doubled. On iOS GameKit delivered whenever a packet came; here the
 * main thread delivers at its vertical blank, right when the PS2 thread
 * starts its frame, and both games then waited for a message one of them had
 * lost (a PS Vita and Vita3K, 2026-11-04: 840 + 849 messages sent, all 849 +
 * 840 delivered, then "send timeout" on both). So hooks on both PS2 functions
 * (nolock) and the delivery take one lock. */
static SceKernelLwMutexWork rx_lock __attribute__((aligned(8)));
static int rx_ready;

static int rx_take(svc_hook *h, svc_regs *r, uint32_t *user)
{
	(void)h;
	(void)r;
	(void)user;
	sceKernelLockLwMutex(&rx_lock, 1, NULL);
	return SVC_RUN;
}

static void rx_give(svc_hook *h, uint32_t res[2], uint32_t user)
{
	(void)h;
	(void)res;
	(void)user;
	sceKernelUnlockLwMutex(&rx_lock, 1);
}

SVC_HOOK_CODE(h_249768, "\tpush\t{r4, r5, r6, r7, lr}\n\tadd\tr7, sp, #12\n\tpush.w\t{r8, r10, r11}\n");
static svc_hook h_249768 = {
	.addr = 0x249768, .nreloc = 8, .name = "gamekit:takeReceived", .before = rx_take, .after = rx_give,
	.entry = h_249768_entry, .tramp_fn = h_249768_tramp, .nolock = 1,
};
SVC_HOOK_CODE(h_249710, "\tpush\t{r4, r5, r7, lr}\n\tmovw\tr4, #0x600\n\tadd\tr7, sp, #8\n");
static svc_hook h_249710 = {
	.addr = 0x249710, .nreloc = 8, .name = "gamekit:clearReceived", .before = rx_take, .after = rx_give,
	.entry = h_249710_entry, .tramp_fn = h_249710_tramp, .nolock = 1,
};

void gamekit_install(void)
{
	sceKernelCreateLwMutex(&rx_lock, "gk_receive", 2 /* recursive */, 0, NULL);
	if (!svc_code_matches(0x249768, "f0b503af2de9000d81b040f2") || !svc_code_matches(0x249710, "b0b540f2006402afc0f63034") ||
	    svc_hook_install(&h_249768) != 0 || svc_hook_install(&h_249710) != 0) {
		tlog("gamekit: FUN_00249768 / FUN_00249710 mismatch: rx queue unlocked");
		return;
	}
	rx_ready = 1;
}

static void rx_lock_take(void)
{
	if (rx_ready)
		HLE_BLOCKING(sceKernelLockLwMutex(&rx_lock, 1, NULL));   /* the PS2 thread holds it for microseconds */
}

static void rx_lock_give(void)
{
	if (rx_ready)
		sceKernelUnlockLwMutex(&rx_lock, 1);
}

static void gk_tick(double now_ms, void *arg)
{
	(void)now_ms;
	(void)arg;
	id s = link_session;
	if (!s)
		return;
	gks_st *st = SS(s);
	uint8_t buf[NP_MSG_MAX];
	uint32_t pool = objc_pool_push();
	for (int k = 0; k < 128 && link_session == s; k++) {
		rx_lock_take();
		if (link_session != s) {   /* the game left meanwhile (the lock was waited for without the HLE lock) */
			rx_lock_give();
			break;
		}
		if (st->handler && !game_room(st->handler)) {
			rx_lock_give();
			static int told;
			if (!told++)
				tlog("gamekit: game rx queue full: messages held in link");
			break;
		}
		int n = np_recv(buf, sizeof(buf));
		if (n < 0 || !st->handler) {
			rx_lock_give();
			if (n < 0)
				break;
			continue;
		}
		id data = MSG(CLS("NSData"), S("dataWithBytes:length:"), (uint32_t)(uintptr_t)buf, (uint32_t)n);
		MSG(st->handler, S("receiveData:fromPeer:inSession:context:"), data, peer_them, s, st->context);
		rx_lock_give();
	}
	if (link_session == s && !st->told_gone && np_link_state() == NP_PEER_GONE) {
		st->told_gone = 1;
		tlog("gamekit: peer gone: GKPeerStateDisconnected");
		if (st->delegate && objc_responds(st->delegate, S("session:peer:didChangeState:")))
			MSG(st->delegate, S("session:peer:didChangeState:"), s, peer_them, (uint32_t)GK_DISCONNECTED);
	}
	objc_pool_pop(pool);
}

static void gk_init_once(void)
{
	static int done;
	if (done)
		return;
	done = 1;
	peer_us = nsstr_const("1000000001");
	peer_them = nsstr_const("1000000002");
	rl_add_frame_source(gk_tick, NULL);
}

/* ---- GKSession ---------------------------------------------------------------------- */

id gks_m_init(id self, SEL _cmd, id session_id, id name, int mode)
{
	(void)_cmd;
	gk_init_once();
	gks_st *s = SS(self);
	s->session_id = copy_obj(session_id);
	s->display_name = copy_obj(name);
	s->mode = mode;
	return self;
}

id gks_m_delegate(id self, SEL _cmd) { (void)_cmd; return SS(self)->delegate; }
void gks_m_set_delegate(id self, SEL _cmd, id d) { (void)_cmd; SS(self)->delegate = d; }

void gks_m_set_handler(id self, SEL _cmd, id handler, uint32_t context)
{
	(void)_cmd;
	gks_st *s = SS(self);
	s->handler = handler;
	s->context = context;
}

static signed char send_data(id self, id data, int mode, uint32_t error)
{
	if (error)
		*(volatile uint32_t *)(uintptr_t)error = 0;
	if (self != link_session || !data)
		return 0;
	const void *p = (const void *)(uintptr_t)MSG(data, S("bytes"));
	int n = (int)MSG(data, S("length"));
	return np_send(p, n, mode == GK_RELIABLE) ? 1 : 0;
}

signed char gks_m_send(id self, SEL _cmd, id data, id peers, int mode, uint32_t error)
{
	(void)_cmd;
	(void)peers;   /* there is one other console */
	return send_data(self, data, mode, error);
}

signed char gks_m_send_all(id self, SEL _cmd, id data, int mode, uint32_t error)
{
	(void)_cmd;
	return send_data(self, data, mode, error);
}

static void detach(id self)
{
	if (self && self == link_session) {
		np_close();
		link_session = 0;
		tlog("gamekit: session detached from link");
	}
}

void gks_m_disconnect(id self, SEL _cmd) { (void)_cmd; detach(self); }
void gks_m_disconnect_peer(id self, SEL _cmd, id peer) { (void)_cmd; (void)peer; detach(self); }
void gks_m_set_available(id self, SEL _cmd, signed char v) { (void)_cmd; SS(self)->available = v != 0; }
signed char gks_m_available(id self, SEL _cmd) { (void)_cmd; return (signed char)SS(self)->available; }
void gks_m_set_timeout(id self, SEL _cmd, double t) { (void)_cmd; SS(self)->timeout = t; }
double gks_m_timeout(id self, SEL _cmd) { (void)_cmd; return SS(self)->timeout; }
id gks_m_peer_id(id self, SEL _cmd) { (void)self; (void)_cmd; gk_init_once(); return peer_us; }
id gks_m_display_name(id self, SEL _cmd) { (void)_cmd; return SS(self)->display_name; }
id gks_m_session_id(id self, SEL _cmd) { (void)_cmd; return SS(self)->session_id; }
int gks_m_mode(id self, SEL _cmd) { (void)_cmd; return SS(self)->mode; }

id gks_m_display_name_for(id self, SEL _cmd, id peer)
{
	(void)_cmd;
	gk_init_once();
	if (peer && peer == peer_them) {
		np_status st;
		np_status_get(&st);
		return nsstr(st.peer_name);
	}
	return SS(self)->display_name;
}

id gks_m_peers(id self, SEL _cmd, int state)
{
	(void)_cmd;
	gk_init_once();
	if (state == GK_CONNECTED && self == link_session && np_link_state() == NP_LINKED)
		return MSG(CLS("NSArray"), S("arrayWithObject:"), peer_them);
	return MSG(CLS("NSArray"), S("array"));
}

void gks_m_dealloc(id self, SEL _cmd)
{
	detach(self);
	SUPER("GKSession", self, _cmd);
}

/* ---- GKPeerPickerController ---------------------------------------------------------- */

id gkp_m_init(id self, SEL _cmd)
{
	(void)_cmd;
	gk_init_once();
	PS(self);
	return self;
}

id gkp_m_delegate(id self, SEL _cmd) { (void)_cmd; return PS(self)->delegate; }
void gkp_m_set_delegate(id self, SEL _cmd, id d) { (void)_cmd; PS(self)->delegate = d; }
signed char gkp_m_visible(id self, SEL _cmd) { (void)_cmd; return (signed char)PS(self)->visible; }
uint32_t gkp_m_mask(id self, SEL _cmd) { (void)_cmd; return PS(self)->mask; }
void gkp_m_set_mask(id self, SEL _cmd, uint32_t m) { (void)_cmd; PS(self)->mask = m; }

/* the lobby found the other console: the delegate makes the session and is told */
static void picker_connected(void *arg)
{
	id picker = (id)(uintptr_t)arg;
	gkp_st *p = PS(picker);
	if (p->visible) {
		p->visible = 0;
		id d = p->delegate;
		id session = 0;
		if (d && objc_responds(d, S("peerPickerController:sessionForConnectionType:")))
			session = MSG(d, S("peerPickerController:sessionForConnectionType:"), picker, (uint32_t)GK_NEARBY);
		if (!session) {
			session = MSG(MSG(CLS("GKSession"), S("alloc")), S("initWithSessionID:displayName:sessionMode:"), 0, 0, 2);
			objc_autorelease(session);
		}
		link_session = session;
		SS(session)->told_gone = 0;
		tlog("gamekit: connected: -peerPickerController:didConnectPeer:toSession:");
		if (d && objc_responds(d, S("peerPickerController:didConnectPeer:toSession:")))
			MSG(d, S("peerPickerController:didConnectPeer:toSession:"), picker, peer_them, session);
	}
	objc_release(picker);   /* -show's */
}

static void picker_cancelled(void *arg)
{
	id picker = (id)(uintptr_t)arg;
	gkp_st *p = PS(picker);
	if (p->visible) {
		p->visible = 0;
		id d = p->delegate;
		tlog("gamekit: lobby cancelled: -peerPickerControllerDidCancel:");
		if (d && objc_responds(d, S("peerPickerControllerDidCancel:")))
			MSG(d, S("peerPickerControllerDidCancel:"), picker);
	}
	objc_release(picker);
}

/* mvc2_lobby.c, when the lobby closes by itself (on the main thread) */
static void lobby_done(int ok, void *arg)
{
	PS((id)(uintptr_t)arg)->closing = 1;
	rl_post(ok ? picker_connected : picker_cancelled, arg);
}

void gkp_m_show(id self, SEL _cmd)
{
	(void)_cmd;
	gkp_st *p = PS(self);
	if (p->visible)
		return;
	p->visible = 1;
	p->closing = 0;
	objc_retain(self);   /* UIKit keeps a shown picker alive */
	tlog("gamekit: -[GKPeerPickerController show] -> lobby");
	mvc2_lobby_open(lobby_done, (void *)(uintptr_t)self);
}

void gkp_m_dismiss(id self, SEL _cmd)
{
	(void)_cmd;
	gkp_st *p = PS(self);
	if (!p->visible)
		return;
	p->visible = 0;
	if (p->closing)
		return;           /* the posted callout releases */
	mvc2_lobby_close();   /* without its callback */
	objc_release(self);
}

void gkp_m_dealloc(id self, SEL _cmd)
{
	SUPER("GKPeerPickerController", self, _cmd);
}
