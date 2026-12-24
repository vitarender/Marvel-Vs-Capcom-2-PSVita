/* UDP online netplay interface. */
#ifndef NETPLAY_H
#define NETPLAY_H

#include <stdint.h>

enum {
	NP_OFF,          /* not started, or stopped */
	NP_STARTING,     /* the network, the server's address */
	NP_HELLO,        /* waiting for the server's answer */
	NP_LOBBY,        /* in the lobby: create, list, join */
	NP_HOSTING,      /* a room of ours is open */
	NP_JOINING,      /* asked to join a room */
	NP_PUNCHING,     /* paired: reaching the other console */
	NP_LINKED,       /* the link is up (straight or through the server) */
	NP_PEER_GONE,    /* the other console left, or was not heard from */
	NP_FAILED,       /* the network or the server failed: see err */
};

#define NP_NAME_MAX 32
#define NP_CAPS_MAX 96
#define NP_ROOMS_MAX 16
#define NP_MSG_MAX 255

/* Players have no names: the one who opened the room is the Host, the one
 * who joined it the Guest, and a room is its number (the server's, the
 * lowest free from 1; with an older server, its place in the list). No text
 * a player wrote is sent or shown. */
typedef struct {
	uint32_t id;
	int num;
	int relay;               /* 1 server relay, 0 peer to peer, -1 unknown (an older server) */
	char caps[NP_CAPS_MAX + 1];
} np_room;

typedef struct {
	int state;
	char err[256];           /* why NP_FAILED, or the last refusal (of the server, or of a too long ping) */
	uint32_t err_serial;     /* counts the errors, so a new one can be told from an old one */
	char server[64];         /* conf.ini's custom_server; empty for the official one (its address is not shown) */
	int official;            /* the build's official server */
	char caps[NP_CAPS_MAX + 1];
	int room_num;            /* our room's number once open; 0 unknown (an older server) */
	int room_relay;          /* our room is a server relay room */
	int nrooms;
	uint32_t rooms_serial;   /* counts the room lists received */
	np_room rooms[NP_ROOMS_MAX];
	char peer_name[NP_NAME_MAX + 1], peer_caps[NP_CAPS_MAX + 1];   /* peer_name: "Host" or "Guest" */
	int role;                /* 0 the room's host, 1 the guest */
	int relay;               /* the link goes through the server */
	int rtt_ms;              /* the link's round trip, -1 unknown */
	int ping_ms;             /* the round trip to the other console (pings, once linked), -1 unknown */
	int srv_ping_ms;         /* the round trip to the lobby server, -1 unknown */
	int delay;               /* the input delay both consoles agreed (frames, 1-7); 0 not yet */
	int online;              /* players online by the server (addresses that used the lobby in the last 5 minutes), -1 unknown */
} np_status;

/* The lobby. np_lobby_start starts the network (once) and says hello to the
 * server of conf.ini's "custom_server" (empty: the official one); the others
 * act on the state reached. */
void np_lobby_start(const char *caps);
/* relay: everything through the server for both consoles (the host's choice);
 * else peer to peer, through the server only when the routers block it */
void np_lobby_create(int relay);
void np_lobby_list(void);
void np_lobby_join(uint32_t room);
void np_lobby_leave(void);     /* back to NP_LOBBY: closes our room, or the link */
void np_lobby_stop(void);      /* NP_OFF: leaves the server; the thread stays */
void np_status_get(np_status *s);
/* np_status's ping_ms and srv_ping_ms alone (cheap: for a text drawn every frame) */
void np_pings(int *peer_ms, int *server_ms);

/* The link (GKSession, services/gamekit.c). */
int np_link_state(void);
int np_send(const void *p, int n, int reliable);   /* 1 sent (queued), 0 not linked */
int np_recv(void *p, int cap);                     /* a message's length, or -1 when none */
void np_close(void);                               /* says bye to the other console */

#endif
