/* UDP online netplay transport (lobby protocol, hole punching, relay, adaptive delay). */
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "log.h"
#include "netplay.h"
#include "services.h"

#define PROTO 1
enum { T_HELLO = 1, T_WELCOME, T_CREATE, T_CREATED, T_LIST, T_ROOMS, T_JOIN, T_PEER, T_ERROR, T_LEAVE, T_KEEP, T_RELAY,
       T_SPING, T_SPONG };
enum { T_PUNCH = 0x20, T_PUNCH_ACK, T_DATA, T_BYE, T_PING, T_PONG };
enum { E_NO_ROOM = 1, E_FULL, E_UNKNOWN };
#define F_RELIABLE 1
#define F_CTRL 2                /* the link's own message (the input delay), not the game's */

#define DEFAULT_PORT 25668      /* tools/lobby_server.py's, when conf.ini's lobby gives no port */
#ifndef MVC2_LOBBY_DEFAULT
#define MVC2_LOBBY_DEFAULT ""   /* no server built in */
#endif
#define NET_MEM (256 * 1024)
#define HELLO_MS 700.0          /* a hello again until the server answers */
#define HELLO_TRIES 12          /* about 8 seconds */
#define KEEP_MS 3000.0          /* the server forgets a console after 15 s */
#define KEEP_HOST_MS 1000.0     /* while hosting: a lost PEER comes again with the keep's answer */
#define RETRY_MS 700.0          /* CREATE and JOIN again until answered (UDP loses packets) */
#define JOIN_MS 5000.0
#define PUNCH_EVERY_MS 60.0
#define PUNCH_MS 2500.0         /* then through the server */
#define GAP_MS 4.0              /* new messages wait this long for others to share a packet */
#define ACK_MS 12.0             /* an acknowledgement waits this long for a packet to ride */
#define RESEND_MIN_MS 40.0      /* a message not acknowledged goes again after the round trip, at least this */
#define IDLE_MS 100.0           /* an empty DATA (the ack, and alive) when nothing else went */
#define LINK_TIMEOUT_MS 10000.0 /* GKSession's disconnect timeout, as the game sets it */
#define MAX_PKT 1200
#define PING_EVERY_MS 40.0
#define PING_N 12
#define PING_LATE_MS 400.0      /* after the last ping, the answers still on their way */
#define PING_WAIT_MS 2500.0     /* the host decides with the answers it has by then */
/* What a game message takes beyond the network's round trip, both ways: up
 * to GAP_MS here, this thread's tick, and up to a frame until the main thread
 * hands it to the game (gamekit.c). With 10% more for the round trip's
 * changes this gave 60 frames a second in Vita3K at 1 ms (lead 1) and at
 * 166 ms through the server (lead 7; 6 gave 58.5). */
#define DELIVERY_MS 28.0
#define DELAY_MAX 7             /* the game's pad rings hold 8 frames (mvc2_lobby.c) */
#define PING_LIMIT_MS 200       /* a match needs a round trip of at most this (conf.ini netmaxping; 0: none) */
#define REJECT_WAIT_MS 1500.0   /* the host leaves once the guest has its refusal, or after this */
#define LIVE_PING_MS 1000.0     /* once the delay is agreed: the round trip shown (mvc2_lobby.c) */
#define SRV_PING_MS 2000.0      /* the lobby server's round trip, while it is known */
#define RTT_N 5                 /* the last answers kept; their median is shown */

#define OUT_N 256
#define IN_N 512
#define STASH_N 256
#define UNREL_N 32

typedef struct {
	uint16_t seq;
	uint8_t flags, len;
	uint8_t tries;   /* reliable out: the packets it went in */
	double last;     /* and when it last went */
	uint8_t b[NP_MSG_MAX];
} msg;

static struct {
	int started, sock, net_ready;
	SceUID thread;
	SceKernelLwMutexWork lock;
	/* the server: conf.ini's custom_server, else the build's (official: its address is never shown) */
	char server[64];
	int official;
	uint32_t srv_ip;            /* network order */
	uint16_t srv_port;          /* host order (as every port here) */
	/* us */
	char caps[NP_CAPS_MAX + 1];
	uint32_t cid, loc_ip;
	uint16_t loc_port;
	int force_relay;            /* conf.ini netrelay: every session through the server */
	int relay_only;             /* this session: through the server only (the room's mode) */
	/* the lobby */
	int state;
	char err[256];
	uint32_t err_serial;
	double t_hello, t_keep, t_join, t_create;
	int hello_tries, want;      /* want: T_CREATE or T_LIST once the server answered */
	int creating;               /* a CREATE not answered yet */
	int room_relay;             /* the room we open (or opened) is a relay room */
	int room_num;               /* its number, from CREATED; 0 unknown */
	uint32_t join_room;
	int nrooms;
	uint32_t rooms_serial;
	np_room rooms[NP_ROOMS_MAX];
	/* the other console */
	uint32_t sid;
	int role;
	uint32_t p_pub_ip, p_loc_ip;
	uint16_t p_pub_port, p_loc_port;
	char peer_name[NP_NAME_MAX + 1], peer_caps[NP_CAPS_MAX + 1];
	int direct, relay;
	uint32_t d_ip;
	uint16_t d_port;
	double t_paired, t_punch, t_rx, t_tx;
	/* reliable messages out, oldest first */
	msg out[OUT_N];
	double sent_at[OUT_N];
	int out_head, out_n, dirty;
	uint16_t next_seq;
	msg unrel[UNREL_N];
	int unrel_n;
	/* in */
	uint16_t expect;
	msg stash[STASH_N];
	uint8_t stashed[STASH_N];
	int ack_due;
	msg inq[IN_N];
	int inq_head, inq_n;
	/* the input delay: the round trip measured once linked, then the host's choice */
	double t_linked, t_ping;
	int pings, pongs;
	int pong_ms[PING_N];
	int delay;                  /* frames; 0 not chosen (host) or not received (guest) */
	int delay_ready;            /* the host: the guest acknowledged it; the guest: received */
	uint16_t delay_seq;         /* the host: the message that carries it */
	int force_delay;            /* conf.ini netdelay (the host's counts), 0 none */
	int max_ping;               /* conf.ini netmaxping (the host's counts): a longer round trip, no match; 0 none */
	int reject_ms;              /* the round trip that was too long (the host's refusal, sent or received); 0 none */
	int reject_acked;           /* the host: the guest has the refusal */
	uint16_t reject_seq;        /* the host: the message that carries it */
	double t_reject;
	/* the round trips shown: the other console's (pings) and the server's */
	int peer_ms[RTT_N], peer_n, peer_i;
	int srv_ms[RTT_N], srv_n, srv_i;
	int srv_echo;               /* the server answers SPING (else WELCOME and ROOMS are timed) */
	int online;                 /* players online, from the server's SPONG; -1 unknown */
	int srv_pings;              /* SPING sent */
	int srv_told;               /* the log said it does not echo */
	double t_srv_ping, t_list;
	/* numbers for the log */
	int rtt;
	uint32_t pk_out, pk_in, resent, t_stats;
	uint32_t msg_out, msg_in;   /* the game's messages queued and delivered */
	int inq_max;                /* the most waiting for the game, since the last stats line */
} N = { .sock = -1, .rtt = -1 };

static double now_ms(void) { return (double)sceKernelGetProcessTimeWide() / 1000.0; }
static void lock(void) { sceKernelLockLwMutex(&N.lock, 1, NULL); }
static void unlock(void) { sceKernelUnlockLwMutex(&N.lock, 1); }

/* a round trip into the last RTT_N, and their median (-1 without any) */
static void rtt_add(int *ring, int *n, int *i, int ms)
{
	ring[*i] = ms;
	*i = (*i + 1) % RTT_N;
	if (*n < RTT_N)
		(*n)++;
}

static int rtt_median(const int *ring, int n)
{
	if (!n)
		return -1;
	int s[RTT_N];
	memcpy(s, ring, n * sizeof(s[0]));
	for (int a = 1; a < n; a++)   /* insertion sort: 5 at most */
		for (int b = a; b > 0 && s[b - 1] > s[b]; b--) {
			int x = s[b];
			s[b] = s[b - 1];
			s[b - 1] = x;
		}
	return s[n / 2];
}

/* ---- packets ----------------------------------------------------------------------- */

static int hdr(uint8_t *b, int type)
{
	b[0] = 'M';
	b[1] = 'V';
	b[2] = PROTO;
	b[3] = (uint8_t)type;
	return 4;
}

static void put16(uint8_t *b, int *o, uint16_t v)
{
	b[(*o)++] = (uint8_t)v;
	b[(*o)++] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *b, int *o, uint32_t v)
{
	for (int i = 0; i < 4; i++)
		b[(*o)++] = (uint8_t)(v >> (8 * i));
}

static uint16_t get16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }
static uint32_t get32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }

static void put_text(uint8_t *b, int *o, const char *s, int max)
{
	int n = (int)strlen(s);
	if (n > max)
		n = max;
	b[(*o)++] = (uint8_t)n;
	memcpy(b + *o, s, n);
	*o += n;
}

/* a text of the packet at *o into s (size max + 1); 0 when the packet is too short */
static int get_text(const uint8_t *b, int n, int *o, char *s, int max)
{
	if (*o >= n)
		return 0;
	int len = b[*o];
	if (*o + 1 + len > n)
		return 0;
	int k = len < max ? len : max;
	memcpy(s, b + *o + 1, k);
	s[k] = 0;
	*o += 1 + len;
	return 1;
}

static void send_to(uint32_t ip, uint16_t port, const uint8_t *b, int n)
{
	if (N.sock < 0 || !ip || !port)
		return;
	SceNetSockaddrIn a;
	memset(&a, 0, sizeof(a));
	a.sin_len = sizeof(a);
	a.sin_family = SCE_NET_AF_INET;
	a.sin_port = sceNetHtons(port);
	a.sin_addr.s_addr = ip;
	sceNetSendto(N.sock, b, (unsigned)n, 0, (const SceNetSockaddr *)&a, sizeof(a));
	N.pk_out++;
}

static void send_server(const uint8_t *b, int n) { send_to(N.srv_ip, N.srv_port, b, n); }

/* a packet for the other console: straight, or in a RELAY through the server */
static void send_peer(const uint8_t *b, int n)
{
	if (N.direct && !N.relay) {
		send_to(N.d_ip, N.d_port, b, n);
		return;
	}
	uint8_t r[MAX_PKT + 16];
	int o = hdr(r, T_RELAY);
	put32(r, &o, N.sid);
	r[o++] = (uint8_t)N.role;
	memcpy(r + o, b, n);
	send_server(r, o + n);
}

static void set_err(const char *text)
{
	snprintf(N.err, sizeof(N.err), "%s", text);
	N.err_serial++;
	tlog("net: %s", text);
}

static void fail(const char *text)
{
	set_err(text);
	N.state = NP_FAILED;
}

/* ---- the lobby ------------------------------------------------------------------------- */

static void hello(double t)
{
	uint8_t b[256];
	int o = hdr(b, T_HELLO);
	put32(b, &o, N.cid);
	memcpy(b + o, &N.loc_ip, 4);
	o += 4;
	put16(b, &o, N.loc_port);
	put_text(b, &o, "", NP_NAME_MAX);   /* players have no names */
	put_text(b, &o, N.caps, NP_CAPS_MAX);
	send_server(b, o);
	N.t_hello = t;
	N.hello_tries++;
}

static void to_server(int type, uint32_t arg, int with_arg)
{
	uint8_t b[16];
	int o = hdr(b, type);
	put32(b, &o, N.cid);
	if (with_arg)
		put32(b, &o, arg);
	send_server(b, o);
	N.t_keep = now_ms();
	if (type == T_LIST)
		N.t_list = N.t_keep;   /* ROOMS times the server when it does not echo */
}

/* CREATE with the room's mode (an older server reads only the cid) */
static void send_create(void)
{
	uint8_t b[16];
	int o = hdr(b, T_CREATE);
	put32(b, &o, N.cid);
	b[o++] = (uint8_t)N.room_relay;
	send_server(b, o);
	N.t_keep = now_ms();
}

static void srv_ping(double t)
{
	uint8_t b[16];
	int o = hdr(b, T_SPING);
	put32(b, &o, N.cid);
	put32(b, &o, (uint32_t)t);
	send_server(b, o);
	N.t_srv_ping = t;
	/* it answers the rest (we are in the lobby) but not pings: an older server */
	if (++N.srv_pings >= 4 && !N.srv_echo && N.state >= NP_LOBBY && !N.srv_told) {
		N.srv_told = 1;
		tlog("net: lobby ping unanswered: rtt from other replies");
	}
}

/* a round trip to the server; `echo`: an SPONG's (then the others are not taken) */
static void srv_time(double ms, int echo)
{
	if (echo && !N.srv_echo) {
		N.srv_echo = 1;
		tlog("net: lobby ping %d ms", (int)ms);
	} else if (!echo && N.srv_echo)
		return;
	if (ms >= 0 && ms < 5000)
		rtt_add(N.srv_ms, &N.srv_n, &N.srv_i, (int)ms);
}

static void peer_reset(void)
{
	N.sid = 0;
	N.direct = N.relay = 0;
	N.out_head = N.out_n = N.dirty = N.unrel_n = 0;
	N.next_seq = 1;
	N.expect = 1;
	memset(N.stashed, 0, sizeof(N.stashed));
	N.ack_due = 0;
	N.inq_head = N.inq_n = 0;
	N.rtt = -1;
	N.pings = N.pongs = 0;
	N.delay = N.delay_ready = 0;
	N.delay_seq = 0;
	N.peer_n = N.peer_i = 0;
	N.reject_ms = N.reject_acked = 0;
	N.reject_seq = 0;
}

static void punch(double t)
{
	uint8_t b[16];
	int o = hdr(b, T_PUNCH);
	put32(b, &o, N.sid);
	b[o++] = (uint8_t)N.role;
	put32(b, &o, (uint32_t)t);
	send_to(N.p_pub_ip, N.p_pub_port, b, o);
	if (N.p_loc_ip && (N.p_loc_ip != N.p_pub_ip || N.p_loc_port != N.p_pub_port))
		send_to(N.p_loc_ip, N.p_loc_port, b, o);
	N.t_punch = t;
}

/* "ip:port", for a custom server's address only: the log never holds a
 * player's address (log.txt files get shared), only what kind of path it is */
static void addr_text(uint32_t ip, uint16_t port, char *s, int size)
{
	char a[16] = "?";
	sceNetInetNtop(SCE_NET_AF_INET, &ip, a, sizeof(a));
	snprintf(s, size, "%s:%u", a, (unsigned)port);
}

/* the straight path to the other console, as the log says it */
static const char *path_kind(uint32_t ip)
{
	return ip == N.p_loc_ip && N.p_loc_ip != N.p_pub_ip ? "lan" : "internet";
}

static void paired(const uint8_t *b, int n, double t)
{
	if (n < 4 + 4 + 1 + 6 + 6)
		return;
	peer_reset();
	int o = 4;
	N.sid = get32(b + o);
	o += 4;
	N.role = b[o++] ? 1 : 0;
	memcpy(&N.p_pub_ip, b + o, 4);
	N.p_pub_port = get16(b + o + 4);
	o += 6;
	memcpy(&N.p_loc_ip, b + o, 4);
	N.p_loc_port = get16(b + o + 4);
	o += 6;
	char name[NP_NAME_MAX + 1];   /* an older server sends the other's name: never used */
	if (!get_text(b, n, &o, name, NP_NAME_MAX) || !get_text(b, n, &o, N.peer_caps, NP_CAPS_MAX)) {
		N.sid = 0;
		return;
	}
	int mode = o < n ? b[o] : -1;   /* the room's: 1 relay; -1 an older server */
	snprintf(N.peer_name, sizeof(N.peer_name), "%s", N.role ? "Host" : "Guest");
	N.relay_only = N.force_relay || mode == 1 || (!N.role && N.room_relay);
	if (N.relay_only)
		tlog("net: paired peer=%s self=%s mode=relay", N.peer_name,
		     N.role ? "Guest" : "Host");
	else
		tlog("net: paired peer=%s self=%s mode=p2p", N.peer_name, N.role ? "Guest" : "Host");
	N.state = NP_PUNCHING;
	N.t_paired = N.t_rx = t;
	if (!N.relay_only)
		punch(t);
}

static void link_up(double t)
{
	N.state = NP_LINKED;
	N.t_rx = N.t_tx = t;
	N.t_stats = (uint32_t)t;
	N.t_linked = t;
	N.t_ping = 0;   /* the first ping at once */
	if (N.direct && !N.relay)
		tlog("net: linked peer=%s path=direct (%s) in %d ms", N.peer_name, path_kind(N.d_ip), (int)(t - N.t_paired));
	else
		tlog("net: linked peer=%s path=relay in %d ms", N.peer_name, (int)(t - N.t_paired));
}

static void take_direct(uint32_t ip, uint16_t port, double t)
{
	if (N.direct && N.d_ip == ip && N.d_port == port && !N.relay)
		return;
	int was_relay = N.relay;
	N.direct = 1;
	N.relay = 0;
	N.d_ip = ip;
	N.d_port = port;
	if (N.state == NP_PUNCHING)
		link_up(t);
	else if (was_relay)
		tlog("net: direct path open peer=%s (%s): relay off", N.peer_name, path_kind(ip));
}

/* ---- the link: messages ------------------------------------------------------------------ */

/* the round trip was too long for a match: the error the lobby shows (the
 * description font has no comma) */
static void too_slow(int ms, int limit)
{
	char m[200];
	snprintf(m, sizeof(m), "The ping between the two players is %d ms. An optimal match needs %d ms or less: "
	         "this one can't start. Try again later or with another player.", ms, limit);
	set_err(m);
}

/* the link's own messages: the host's input delay ('D' frames), or its
 * refusal ('X' round trip, limit: u16 each) */
static void ctrl_in(const uint8_t *p, int len)
{
	if (len >= 2 && p[0] == 'D' && N.role && p[1] >= 1 && p[1] <= DELAY_MAX && !N.delay_ready && !N.reject_ms) {
		N.delay = p[1];
		N.delay_ready = 1;
		tlog("net: input delay %d frames (from host)", N.delay);
	} else if (len >= 5 && p[0] == 'X' && N.role && !N.delay_ready && !N.reject_ms) {
		N.reject_ms = get16(p + 1);
		if (!N.reject_ms)
			N.reject_ms = 1;
		too_slow(get16(p + 1), get16(p + 3));
		N.state = NP_PEER_GONE;   /* the lobby shows the error and leaves */
	}
}

static void deliver(int flags, const uint8_t *p, int len)
{
	if (flags & F_CTRL) {
		ctrl_in(p, len);
		return;
	}
	if (N.inq_n >= IN_N) {
		static int told;
		if (!told++)
			tlog("net: game rx queue full (%d msgs): dropping", IN_N);
		return;
	}
	msg *m = &N.inq[(N.inq_head + N.inq_n) % IN_N];
	m->len = (uint8_t)len;
	memcpy(m->b, p, len);
	N.inq_n++;
	N.msg_in++;
	if (N.inq_n > N.inq_max)
		N.inq_max = N.inq_n;
}

/* The stashed messages next in order, while the game's queue has room. What
 * does not fit stays stashed and unacknowledged (the acknowledgement is the
 * last one delivered), so nothing acknowledged is ever dropped: the game
 * takes its messages only as fast as its own queue allows (gamekit.c). */
static void flush_stash(void)
{
	while (N.inq_n < IN_N) {
		int k = N.expect % STASH_N;
		if (!N.stashed[k] || N.stash[k].seq != N.expect)
			break;
		N.stashed[k] = 0;
		deliver(N.stash[k].flags, N.stash[k].b, N.stash[k].len);
		N.expect++;
		N.ack_due = 1;
	}
}

static void reliable_in(uint16_t seq, int flags, const uint8_t *p, int len)
{
	N.ack_due = 1;
	int16_t d = (int16_t)(uint16_t)(seq - N.expect);
	if (d < 0)
		return;   /* had it */
	if (d == 0 && N.inq_n < IN_N) {
		deliver(flags, p, len);
		N.expect++;
		flush_stash();
		return;
	}
	if (d >= STASH_N)
		return;   /* too far ahead: it comes again */
	int k = seq % STASH_N;
	if (!N.stashed[k]) {
		N.stash[k].seq = seq;
		N.stash[k].flags = (uint8_t)flags;
		N.stash[k].len = (uint8_t)len;
		memcpy(N.stash[k].b, p, len);
		N.stashed[k] = 1;
	}
}

static void acked(uint16_t ack, double t)
{
	while (N.out_n) {
		msg *m = &N.out[N.out_head];
		if ((int16_t)(uint16_t)(m->seq - ack) > 0)
			break;
		double at = N.sent_at[N.out_head];
		if (at > 0 && N.out_n == 1) {   /* the newest acknowledged: a round trip */
			int r = (int)(t - at);
			N.rtt = N.rtt < 0 ? r : (N.rtt * 7 + r) / 8;
		}
		N.out_head = (N.out_head + 1) % OUT_N;
		N.out_n--;
	}
	if (N.reject_ms && !N.reject_acked && !N.role && (int16_t)(uint16_t)(N.reject_seq - ack) <= 0)
		N.reject_acked = 1;
	if (N.delay && !N.delay_ready && !N.role && (int16_t)(uint16_t)(N.delay_seq - ack) <= 0) {
		N.delay_ready = 1;
		tlog("net: input delay acked by guest");
	}
}

static void data_in(const uint8_t *b, int n, double t)
{
	if (n < 11)
		return;
	acked(get16(b + 8), t);
	int cnt = b[10], o = 11;
	for (int i = 0; i < cnt; i++) {
		if (o + 4 > n)
			return;
		uint16_t seq = get16(b + o);
		int flags = b[o + 2], len = b[o + 3];
		o += 4;
		if (o + len > n)
			return;
		if (flags & F_RELIABLE)
			reliable_in(seq, flags, b + o, len);
		else
			deliver(flags, b + o, len);
		o += len;
	}
}

/* when a message not yet acknowledged goes again: after the round trip */
static double rto(void)
{
	double r = N.rtt < 0 ? 150.0 : N.rtt * 1.25 + 15.0;
	return r < RESEND_MIN_MS ? RESEND_MIN_MS : r > 1000.0 ? 1000.0 : r;
}

/* a reliable message goes in a packet when it never went, for its second
 * copy (a lost packet is made good by the next one), or when its round trip
 * passed without an acknowledgement */
static int due(const msg *m, double t)
{
	return m->tries < 2 || t - m->last >= rto();
}

/* one DATA: the ack, the unreliable messages, then the reliable ones due,
 * oldest first, as many as fit */
static void send_data(double t)
{
	uint8_t b[MAX_PKT];
	int o = hdr(b, T_DATA);
	put32(b, &o, N.sid);
	put16(b, &o, (uint16_t)(N.expect - 1));
	int at_n = o++, cnt = 0;
	for (int i = 0; i < N.unrel_n; i++) {
		msg *m = &N.unrel[i];
		if (o + 4 + m->len > MAX_PKT || cnt == 255)
			break;
		put16(b, &o, 0);
		b[o++] = 0;
		b[o++] = m->len;
		memcpy(b + o, m->b, m->len);
		o += m->len;
		cnt++;
	}
	N.unrel_n = 0;
	for (int i = 0; i < N.out_n; i++) {
		int k = (N.out_head + i) % OUT_N;
		msg *m = &N.out[k];
		if (!due(m, t))
			continue;
		if (o + 4 + m->len > MAX_PKT || cnt == 255)
			break;
		if (m->tries >= 2)
			N.resent++;
		if (!m->tries)
			N.sent_at[k] = t;
		if (m->tries < 255)
			m->tries++;
		m->last = t;
		put16(b, &o, m->seq);
		b[o++] = m->flags;
		b[o++] = m->len;
		memcpy(b + o, m->b, m->len);
		o += m->len;
		cnt++;
	}
	b[at_n] = (uint8_t)cnt;
	send_peer(b, o);
	N.t_tx = t;
	N.dirty = N.ack_due = 0;
}

/* a packet now? new messages, an acknowledgement, a copy or a message due again, or alive */
static int send_due(double t)
{
	double since = t - N.t_tx;
	if (N.dirty && since >= GAP_MS)
		return 1;
	if (N.ack_due && since >= ACK_MS)
		return 1;
	if (since >= IDLE_MS)
		return 1;
	for (int i = 0; i < N.out_n; i++) {
		const msg *m = &N.out[(N.out_head + i) % OUT_N];
		if (m->tries && ((m->tries < 2 && t - m->last >= 16.0) || t - m->last >= rto()))
			return 1;
	}
	return 0;
}

static void bye(void)
{
	if (!N.sid)
		return;
	uint8_t b[16];
	int o = hdr(b, T_BYE);
	put32(b, &o, N.sid);
	for (int i = 0; i < 3; i++)
		send_peer(b, o);
}

/* a reliable message into the queue; its seq, or -1 when the queue is full */
static int queue_reliable(const void *p, int n, int flags)
{
	if (N.out_n >= OUT_N)
		return -1;
	int k = (N.out_head + N.out_n) % OUT_N;
	msg *m = &N.out[k];
	m->seq = N.next_seq++;
	m->flags = (uint8_t)flags;
	m->len = (uint8_t)n;
	m->tries = 0;
	m->last = 0;
	memcpy(m->b, p, n);
	N.sent_at[k] = 0;
	N.out_n++;
	N.dirty = 1;
	if (!(flags & F_CTRL))
		N.msg_out++;
	return m->seq;
}

/* ---- the input delay ------------------------------------------------------------------------ */

static void ping(double t)
{
	uint8_t b[16];
	int o = hdr(b, T_PING);
	put32(b, &o, N.sid);
	b[o++] = (uint8_t)N.role;
	put32(b, &o, (uint32_t)t);
	send_peer(b, o);
	N.t_ping = t;
	N.pings++;
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

/* the round trip the pings measured: one that 3 answers in 4 beat (a late
 * answer counts, a single very late one less), -1 without answers; *median:
 * the middle one (what the screen shows) */
static int ping_rtt(int *best, int *worst, int *median)
{
	int s[PING_N], n = N.pongs;
	if (!n)
		return -1;
	memcpy(s, N.pong_ms, n * sizeof(s[0]));
	qsort(s, n, sizeof(s[0]), cmp_int);
	if (best)
		*best = s[0];
	if (worst)
		*worst = s[n - 1];
	if (median)
		*median = s[n / 2];
	return s[n * 3 / 4];
}

/* The game's net code plays a pad `delay` frames after it was sent and waits
 * for the other console's; both then run about 2 * delay frames per round
 * trip of a game message, so 60 frames a second need delay >= 0.03 * that
 * round trip (ms). The frames for a measured round trip of r ms: */
static int delay_for(int r)
{
	return (int)((r * 1.1 + DELIVERY_MS) * 0.03 + 0.999);
}

/* once linked: pings, then the host picks the delay, or refuses the match
 * when the round trip (the median, as the screen shows it) is over the limit */
static void agree_delay(double t)
{
	if (N.pings < PING_N && t - N.t_ping >= PING_EVERY_MS)
		ping(t);
	if (N.role || N.delay || N.reject_ms)
		return;   /* the guest is told; the host's went */
	if (N.pongs < PING_N && !(N.pings >= PING_N && t - N.t_ping >= PING_LATE_MS) && t - N.t_linked < PING_WAIT_MS)
		return;
	int best = 0, worst = 0, med = -1, r = ping_rtt(&best, &worst, &med);
	int judged = med >= 0 ? med : N.rtt;   /* -1: not measured, no refusal */
	if (N.max_ping > 0 && judged > N.max_ping) {
		int ms = judged < 65535 ? judged : 65535;
		uint8_t m[5] = { 'X', (uint8_t)ms, (uint8_t)(ms >> 8), (uint8_t)N.max_ping, (uint8_t)(N.max_ping >> 8) };
		int seq = queue_reliable(m, sizeof(m), F_RELIABLE | F_CTRL);
		if (seq < 0)
			return;
		N.reject_ms = ms;
		N.reject_seq = (uint16_t)seq;
		N.t_reject = t;
		tlog("net: rtt %d ms (median of %d) > limit %d ms: no match", ms, N.pongs, N.max_ping);
		too_slow(ms, N.max_ping);
		return;
	}
	int k = r >= 0 ? delay_for(r) : N.rtt >= 0 ? delay_for(N.rtt) : 4;
	if (N.force_delay)
		k = N.force_delay;
	if (k < 1)
		k = 1;
	if (k > DELAY_MAX)
		k = DELAY_MAX;
	uint8_t m[2] = { 'D', (uint8_t)k };
	int seq = queue_reliable(m, sizeof(m), F_RELIABLE | F_CTRL);
	if (seq < 0)
		return;
	N.delay = k;
	N.delay_seq = (uint16_t)seq;
	if (r >= 0)
		tlog("net: rtt %d ms (%d/%d pongs, %d-%d ms): input delay %d frames%s", r, N.pongs, N.pings, best,
		     worst, k, N.force_delay ? " (netdelay)" : "");
	else
		tlog("net: no pongs, msg rtt %d ms: input delay %d frames%s", N.rtt, k,
		     N.force_delay ? " (netdelay)" : "");
	if (!N.force_delay && r >= 0 && delay_for(r) > DELAY_MAX)
		tlog("net: rtt needs delay > %d frames: below 60 fps", DELAY_MAX);
}

/* ---- what comes in ------------------------------------------------------------------------ */

static void handle_peer(const uint8_t *b, int n, int relayed, uint32_t ip, uint16_t port, double t)
{
	if (n < 8 || b[0] != 'M' || b[1] != 'V' || b[2] != PROTO)
		return;
	if (!N.sid || get32(b + 4) != N.sid || (N.state != NP_PUNCHING && N.state != NP_LINKED))
		return;
	N.pk_in++;
	switch (b[3]) {
	case T_PUNCH:
		/* answered on the path it came by (alone it does not show ours get
		 * through); never in a relay room */
		if (!relayed && n >= 13 && !N.relay_only) {
			uint8_t r[16];
			int o = hdr(r, T_PUNCH_ACK);
			put32(r, &o, N.sid);
			r[o++] = (uint8_t)N.role;
			put32(r, &o, get32(b + 9));
			send_to(ip, port, r, o);
		}
		break;
	case T_PUNCH_ACK:   /* both ways work */
		if (!relayed && !N.relay_only)
			take_direct(ip, port, t);
		break;
	case T_DATA:
	case T_PING:
		N.t_rx = t;
		if (!relayed && !N.direct && !N.relay_only)   /* it sends straight only once our answer reached it */
			take_direct(ip, port, t);
		else if (N.state == NP_PUNCHING) {
			N.relay = 1;
			link_up(t);
		}
		if (b[3] == T_DATA)
			data_in(b, n, t);
		else if (n >= 13) {   /* answered at once, the way our packets go */
			uint8_t r[16];
			int o = hdr(r, T_PONG);
			put32(r, &o, N.sid);
			r[o++] = (uint8_t)N.role;
			put32(r, &o, get32(b + 9));
			send_peer(r, o);
		}
		break;
	case T_PONG:
		N.t_rx = t;
		if (n >= 13) {
			uint32_t d = (uint32_t)t - get32(b + 9);
			if (d < 5000) {
				if (N.pongs < PING_N)
					N.pong_ms[N.pongs++] = (int)d;
				rtt_add(N.peer_ms, &N.peer_n, &N.peer_i, (int)d);
			}
		}
		break;
	case T_BYE:
		N.state = NP_PEER_GONE;
		if (!N.reject_ms)   /* after a refusal its error stays */
			set_err("The other player left.");
		break;
	}
}

static void handle(const uint8_t *b, int n, uint32_t ip, uint16_t port, double t)
{
	if (n < 4 || b[0] != 'M' || b[1] != 'V' || b[2] != PROTO)
		return;
	int type = b[3];
	int from_server = ip == N.srv_ip && port == N.srv_port;
	if (type >= T_PUNCH) {
		handle_peer(b, n, 0, ip, port, t);
		return;
	}
	if (!from_server)
		return;
	switch (type) {
	case T_RELAY:
		if (n >= 9 && N.sid && get32(b + 4) == N.sid)
			handle_peer(b + 9, n - 9, 1, 0, 0, t);
		break;
	case T_SPONG:
		if (n >= 12 && get32(b + 4) == N.cid) {
			srv_time((double)((uint32_t)t - get32(b + 8)), 1);
			if (n >= 14)   /* the players online (an older server sends none) */
				N.online = get16(b + 12);
		}
		break;
	case T_WELCOME:
		if (N.state == NP_HELLO && n >= 14 && get32(b + 4) == N.cid) {
			srv_time(t - N.t_hello, 0);
			/* where the server sees us, said without the address: whether a
			 * router is between, and whether it keeps our port (what hole
			 * punching needs) */
			uint32_t pub;
			memcpy(&pub, b + 8, 4);
			uint16_t pub_port = get16(b + 12);
			tlog("net: lobby welcome after %d hello(s): %s", N.hello_tries,
			     pub == N.loc_ip ? "no NAT"
			     : pub_port == N.loc_port ? "NAT, port kept"
			                              : "NAT, port changed");
			N.state = NP_LOBBY;
			N.t_keep = t;
			if (N.want == T_CREATE) {
				send_create();
				N.creating = 1;
				N.t_create = t;
			} else if (N.want)
				to_server(N.want, 0, 0);
			N.want = 0;
		}
		break;
	case T_CREATED:
		if ((N.state == NP_LOBBY && N.creating) || N.state == NP_HOSTING) {
			if (n >= 10)
				N.room_num = get16(b + 8);   /* an older server sends no number */
			if (N.state != NP_HOSTING)
				tlog("net: room %d open (%s)", N.room_num, N.room_relay ? "relay" : "p2p");
			N.state = NP_HOSTING;
			N.creating = 0;
		}
		break;
	case T_ROOMS:
		if (N.t_list > 0) {
			srv_time(t - N.t_list, 0);
			N.t_list = 0;
		}
		if (n >= 5) {
			int cnt = b[4], o = 5, k = 0;
			for (int i = 0; i < cnt && k < NP_ROOMS_MAX; i++) {
				if (o + 4 > n)
					break;
				np_room *r = &N.rooms[k];
				r->id = get32(b + o);
				o += 4;
				char label[NP_NAME_MAX + 1];
				if (!get_text(b, n, &o, label, NP_NAME_MAX) || !get_text(b, n, &o, r->caps, NP_CAPS_MAX))
					break;
				/* the server's label: the number, "R" after it for a relay room;
				 * an older server sends the host's name: never shown, the room
				 * is then its place in the list, its mode unknown */
				char *end;
				long num = strtol(label, &end, 10);
				if (label[0] >= '0' && label[0] <= '9' && num > 0 && num < 100000 && (!*end || (end[0] == 'R' && !end[1]))) {
					r->num = (int)num;
					r->relay = *end == 'R';
				} else {
					r->num = k + 1;
					r->relay = -1;
				}
				k++;
			}
			N.nrooms = k;
			N.rooms_serial++;
		}
		break;
	case T_PEER:
		if (n >= 8 && N.sid && get32(b + 4) == N.sid)
			break;   /* the server sends it more than once */
		if (N.state == NP_HOSTING || N.state == NP_JOINING || (N.state == NP_LOBBY && N.creating)) {
			N.creating = 0;
			paired(b, n, t);
		}
		break;
	case T_ERROR:
		if (n >= 6) {
			char text[128];
			int o = 5;
			if (!get_text(b, n, &o, text, sizeof(text) - 1))
				text[0] = 0;
			if (b[4] == E_UNKNOWN) {   /* it forgot us (or our address changed): hello again */
				if (N.state >= NP_LOBBY && N.state <= NP_JOINING) {
					N.state = NP_HELLO;
					N.hello_tries = 0;
					hello(t);
				}
			} else {
				char msg_[160];
				snprintf(msg_, sizeof(msg_), "The lobby server says: %s.", text);
				set_err(msg_);
				if (N.state == NP_JOINING)
					N.state = NP_LOBBY;
			}
		}
		break;
	}
}

/* ---- the thread ----------------------------------------------------------------------------- */

static void tick(double t)
{
	if (t - N.t_srv_ping >= SRV_PING_MS)
		srv_ping(t);
	switch (N.state) {
	case NP_HELLO:
		if (t - N.t_hello >= HELLO_MS) {
			if (N.hello_tries >= HELLO_TRIES) {
				char m[128];
				if (N.official)
					snprintf(m, sizeof(m), "No answer from the official lobby server. It may be down: try again later.");
				else
					snprintf(m, sizeof(m), "No answer from the custom server %s.", N.server);
				fail(m);
			} else
				hello(t);
		}
		break;
	case NP_LOBBY:
	case NP_HOSTING:
	case NP_JOINING:
		if (N.state == NP_LOBBY && N.creating && t - N.t_create >= RETRY_MS) {
			if (++N.creating > 8) {
				N.creating = 0;
				set_err("The lobby server did not open the room.");
			} else {
				send_create();
				N.t_create = t;
			}
		}
		if (N.state == NP_JOINING && t - N.t_keep >= RETRY_MS)
			to_server(T_JOIN, N.join_room, 1);
		if (t - N.t_keep >= (N.state == NP_HOSTING ? KEEP_HOST_MS : KEEP_MS))
			to_server(T_KEEP, 0, 0);
		if (N.state == NP_JOINING && t - N.t_join >= JOIN_MS) {
			set_err("The room did not answer.");
			N.state = NP_LOBBY;
		}
		break;
	case NP_PUNCHING:
		if (!N.relay_only && t - N.t_punch >= PUNCH_EVERY_MS)
			punch(t);
		if (N.relay_only || t - N.t_paired >= PUNCH_MS) {
			N.relay = 1;
			link_up(t);
		}
		break;
	case NP_LINKED:
		if (t - N.t_rx >= LINK_TIMEOUT_MS) {
			N.state = NP_PEER_GONE;
			set_err("Lost the connection to the other player.");
			break;
		}
		if (N.reject_ms && !N.role && (N.reject_acked || t - N.t_reject >= REJECT_WAIT_MS)) {
			bye();   /* the guest has the refusal (or did not answer): both leave */
			N.state = NP_PEER_GONE;   /* the lobby shows the error */
			break;
		}
		if (!N.delay_ready)
			agree_delay(t);
		else if (t - N.t_ping >= LIVE_PING_MS)
			ping(t);
		if (send_due(t))
			send_data(t);
		if (N.relay && !N.relay_only && t - N.t_punch >= 1000.0)   /* the straight path may still open */
			punch(t);
		if ((uint32_t)t - N.t_stats >= 10000u) {
			tlog("net: link %s: rtt %d ms, ping %d ms, pkts out %u in %u, resent %u, unacked %d; "
			     "msgs out %u in %u, inq max %d; lobby %d ms",
			     N.relay ? "relay" : "direct", N.rtt, rtt_median(N.peer_ms, N.peer_n), (unsigned)N.pk_out,
			     (unsigned)N.pk_in, (unsigned)N.resent, N.out_n, (unsigned)N.msg_out, (unsigned)N.msg_in, N.inq_max,
			     rtt_median(N.srv_ms, N.srv_n));
			N.t_stats = (uint32_t)t;
			N.inq_max = N.inq_n;
		}
		break;
	}
}

/* the network, the socket and our address; 0 with a message when there is none */
static int net_up(char *why, int size)
{
	if (N.net_ready)
		return 1;
	static uint8_t *mem;
	sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
	if (!mem)
		mem = malloc(NET_MEM);
	SceNetInitParam p = { .memory = mem, .size = NET_MEM, .flags = 0 };
	int r = sceNetInit(&p);
	if (r < 0 && r != (int)0x80410110 /* already */) {
		snprintf(why, size, "The network did not start (0x%08x).", (unsigned)r);
		return 0;
	}
	sceNetCtlInit();
	int st = -1;
	if (sceNetCtlInetGetState(&st) < 0 || st != SCE_NETCTL_STATE_CONNECTED)
		tlog("net: netctl state %d, not connected: trying anyway", st);
	N.sock = sceNetSocket("mvc2_net", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, SCE_NET_IPPROTO_UDP);
	if (N.sock < 0) {
		snprintf(why, size, "No network socket (0x%08x).", (unsigned)N.sock);
		N.sock = -1;
		return 0;
	}
	SceNetSockaddrIn a;
	memset(&a, 0, sizeof(a));
	a.sin_len = sizeof(a);
	a.sin_family = SCE_NET_AF_INET;
	a.sin_port = sceNetHtons((uint16_t)svc_option_int("netport", 0));
	if (sceNetBind(N.sock, (const SceNetSockaddr *)&a, sizeof(a)) < 0)
		tlog("net: bind failed: ephemeral port");
	int timeout = 2000;   /* us: the thread's tick */
	sceNetSetsockopt(N.sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVTIMEO, &timeout, sizeof(timeout));
	unsigned int len = sizeof(a);
	if (sceNetGetsockname(N.sock, (SceNetSockaddr *)&a, &len) >= 0)
		N.loc_port = sceNetNtohs(a.sin_port);
	SceNetCtlInfo info;
	if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info) >= 0)
		sceNetInetPton(SCE_NET_AF_INET, info.ip_address, &N.loc_ip);
	tlog("net: UDP socket on port %u", (unsigned)N.loc_port);
	N.net_ready = 1;
	return 1;
}

/* NP_STARTING: the network and the server's address (a name lookup can take
 * seconds: done without the lock) */
static void connect_server(void)
{
	char why[128], host[64];
	lock();
	snprintf(host, sizeof(host), "%s", N.server);
	unlock();
	int port = DEFAULT_PORT;
	char *colon = strrchr(host, ':');
	if (colon) {
		*colon = 0;
		port = atoi(colon + 1);
	}
	uint32_t ip = 0;
	int ok = net_up(why, sizeof(why));
	if (ok && !host[0]) {
		snprintf(why, sizeof(why), "This build has no lobby server. Put one in the custom server line of ux0:data/mvc2/conf.ini (see the README).");
		ok = 0;
	}
	if (ok && sceNetInetPton(SCE_NET_AF_INET, host, &ip) != 1) {
		ip = 0;
		int rid = sceNetResolverCreate("mvc2_lobby", NULL, 0);
		if (rid >= 0) {
			SceNetInAddr in;
			if (sceNetResolverStartNtoa(rid, host, &in, 3 * 1000 * 1000, 3, 0) >= 0)
				ip = in.s_addr;
			sceNetResolverDestroy(rid);
		}
		if (!ip) {
			if (N.official)
				snprintf(why, sizeof(why), "Can't find the official lobby server.");
			else
				snprintf(why, sizeof(why), "Can't find the custom server %s.", host);
			ok = 0;
		}
	}
	if (ok && (port <= 0 || port > 65535)) {
		snprintf(why, sizeof(why), "The custom server's port in conf.ini is wrong.");
		ok = 0;
	}
	lock();
	if (N.state == NP_STARTING) {
		if (!ok)
			fail(why);
		else {
			N.srv_ip = ip;
			N.srv_port = (uint16_t)port;
			if (N.official)
				tlog("net: lobby server: official");   /* its address is not shown */
			else {
				char a[32];
				addr_text(ip, (uint16_t)port, a, sizeof(a));
				tlog("net: lobby server: custom %s (%s)", N.server, a);
			}
			N.state = NP_HELLO;
			N.hello_tries = 0;
			hello(now_ms());
		}
	}
	unlock();
}

static int net_main(SceSize args, void *argp)
{
	(void)args;
	(void)argp;
	static uint8_t buf[1536];
	for (;;) {
		if (N.state == NP_STARTING) {
			connect_server();
			continue;
		}
		if (N.sock < 0 || N.state == NP_OFF || N.state == NP_FAILED) {
			sceKernelDelayThread(20000);
			continue;
		}
		SceNetSockaddrIn from;
		unsigned int fl = sizeof(from);
		int n = sceNetRecvfrom(N.sock, buf, sizeof(buf), 0, (SceNetSockaddr *)&from, &fl);
		double t = now_ms();
		lock();
		if (n > 0)
			handle(buf, n, from.sin_addr.s_addr, sceNetNtohs(from.sin_port), t);
		tick(t);
		unlock();
		if (n < 0 && n != (int)SCE_NET_ERROR_EAGAIN && n != (int)SCE_NET_ERROR_ETIMEDOUT)
			sceKernelDelayThread(1000);   /* not a timeout: do not spin */
	}
	return 0;
}

/* ---- the API ------------------------------------------------------------------------------- */

void np_lobby_start(const char *caps)
{
	if (!N.started) {
		sceKernelCreateLwMutex(&N.lock, "mvc2_net", 0, 0, NULL);
		N.thread = sceKernelCreateThread("mvc2_net", net_main, 0x58, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
		if (N.thread < 0) {
			tlog("net: no thread (0x%08x)", (unsigned)N.thread);
			return;
		}
		N.started = 1;
		sceKernelStartThread(N.thread, 0, NULL);
	}
	lock();
	snprintf(N.caps, sizeof(N.caps), "%s", caps);
	N.room_relay = N.room_num = 0;
	/* conf.ini's custom_server ("lobby" in earlier builds), else the build's
	 * (CMake MVC2_LOBBY): the official server */
	const char *srv = svc_option_text("custom_server");
	if (!srv || !*srv)
		srv = svc_option_text("lobby");
	N.official = !srv || !*srv;
	snprintf(N.server, sizeof(N.server), "%s", N.official ? MVC2_LOBBY_DEFAULT : srv);
	N.force_relay = svc_switch_file("netrelay");
	N.srv_n = N.srv_i = N.srv_echo = N.srv_pings = N.srv_told = 0;
	N.online = -1;
	N.t_srv_ping = N.t_list = 0;
	N.max_ping = svc_option_int("netmaxping", PING_LIMIT_MS);
	if (N.max_ping < 0)
		N.max_ping = 0;
	N.force_delay = svc_option_int("netdelay", 0);
	if (N.force_delay && (N.force_delay < 1 || N.force_delay > DELAY_MAX)) {
		tlog("net: netdelay=%d out of range 1-%d: ignored", N.force_delay, DELAY_MAX);
		N.force_delay = 0;
	}
	while (!N.cid)
		sceKernelGetRandomNumber(&N.cid, sizeof(N.cid));
	peer_reset();
	N.want = 0;
	N.nrooms = 0;
	N.err[0] = 0;
	N.pk_out = N.pk_in = N.resent = 0;
	N.msg_out = N.msg_in = 0;
	N.inq_max = 0;
	N.state = NP_STARTING;
	unlock();
}

void np_lobby_create(int relay)
{
	lock();
	if (N.state <= NP_LOBBY) {   /* a new room (from NP_HOSTING the server answers with ours again) */
		N.room_relay = relay != 0;
		N.room_num = 0;
	}
	if (N.state == NP_LOBBY || N.state == NP_HOSTING) {
		send_create();
		if (N.state == NP_LOBBY) {
			N.creating = 1;
			N.t_create = now_ms();
		}
	} else if (N.state < NP_LOBBY)
		N.want = T_CREATE;
	unlock();
}

void np_lobby_list(void)
{
	lock();
	if (N.state == NP_LOBBY || N.state == NP_HOSTING)
		to_server(T_LIST, 0, 0);
	else if (N.state < NP_LOBBY)
		N.want = T_LIST;
	unlock();
}

void np_lobby_join(uint32_t room)
{
	lock();
	if (N.state == NP_LOBBY) {
		N.creating = 0;
		N.join_room = room;
		to_server(T_JOIN, room, 1);
		N.state = NP_JOINING;
		N.t_join = now_ms();
	}
	unlock();
}

void np_lobby_leave(void)
{
	lock();
	if (N.state == NP_HOSTING || N.creating || (N.state >= NP_PUNCHING && N.state <= NP_PEER_GONE))
		to_server(T_LEAVE, 0, 0);   /* the server also forgets the pairing it would send again */
	N.creating = 0;
	if (N.state == NP_PUNCHING || N.state == NP_LINKED)
		bye();
	if (N.state >= NP_HOSTING && N.state <= NP_PEER_GONE) {
		peer_reset();
		N.state = NP_LOBBY;
		N.t_keep = 0;   /* a keep at once: the server may have dropped us meanwhile */
	}
	unlock();
}

void np_lobby_stop(void)
{
	if (!N.started)
		return;
	lock();
	if (N.state == NP_PUNCHING || N.state == NP_LINKED)
		bye();
	if (N.state >= NP_LOBBY && N.state <= NP_JOINING)
		to_server(T_LEAVE, 0, 0);
	peer_reset();
	N.creating = 0;
	N.state = NP_OFF;
	unlock();
}

void np_status_get(np_status *s)
{
	memset(s, 0, sizeof(*s));
	s->rtt_ms = s->ping_ms = s->srv_ping_ms = s->online = -1;
	if (!N.started)
		return;
	lock();
	s->state = N.state;
	snprintf(s->err, sizeof(s->err), "%s", N.err);
	s->err_serial = N.err_serial;
	snprintf(s->server, sizeof(s->server), "%s", N.official ? "" : N.server);   /* the official one's is not shown */
	s->official = N.official;
	memcpy(s->caps, N.caps, sizeof(s->caps));
	s->room_num = N.room_num;
	s->room_relay = N.room_relay;
	s->nrooms = N.nrooms;
	s->rooms_serial = N.rooms_serial;
	memcpy(s->rooms, N.rooms, sizeof(s->rooms));
	memcpy(s->peer_name, N.peer_name, sizeof(s->peer_name));
	memcpy(s->peer_caps, N.peer_caps, sizeof(s->peer_caps));
	s->role = N.role;
	s->relay = N.relay || !N.direct;
	s->rtt_ms = N.rtt;
	s->ping_ms = rtt_median(N.peer_ms, N.peer_n);
	s->srv_ping_ms = rtt_median(N.srv_ms, N.srv_n);
	s->delay = N.delay_ready ? N.delay : 0;
	s->online = N.online;
	unlock();
}

void np_pings(int *peer_ms, int *server_ms)
{
	*peer_ms = *server_ms = -1;
	if (!N.started)
		return;
	lock();
	*peer_ms = rtt_median(N.peer_ms, N.peer_n);
	*server_ms = rtt_median(N.srv_ms, N.srv_n);
	unlock();
}

int np_link_state(void)
{
	return N.started ? N.state : NP_OFF;
}

int np_send(const void *p, int n, int reliable)
{
	if (!N.started || n <= 0 || n > NP_MSG_MAX)
		return 0;
	lock();
	int ok = N.state == NP_LINKED;
	if (ok && reliable) {
		if (queue_reliable(p, n, F_RELIABLE) < 0) {
			N.state = NP_PEER_GONE;
			set_err("The other player stopped answering.");
			ok = 0;
		}
	} else if (ok && N.unrel_n < UNREL_N) {
		msg *m = &N.unrel[N.unrel_n++];
		m->seq = 0;
		m->flags = 0;
		m->len = (uint8_t)n;
		memcpy(m->b, p, n);
	}
	if (ok)
		N.dirty = 1;   /* the thread sends it within its 2 ms tick, with what else comes */
	unlock();
	return ok;
}

int np_recv(void *p, int cap)
{
	if (!N.started)
		return -1;
	lock();
	int len = -1;
	if (N.inq_n) {
		msg *m = &N.inq[N.inq_head];
		len = m->len < cap ? m->len : cap;
		memcpy(p, m->b, len);
		N.inq_head = (N.inq_head + 1) % IN_N;
		N.inq_n--;
		flush_stash();   /* what waited for room */
	}
	unlock();
	return len;
}

void np_close(void)
{
	if (!N.started)
		return;
	lock();
	if (N.state == NP_PUNCHING || N.state == NP_LINKED)
		bye();
	if (N.state >= NP_PUNCHING && N.state <= NP_PEER_GONE) {
		peer_reset();
		N.state = NP_OFF;
	}
	unlock();
}
