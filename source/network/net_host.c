/*
	Copyright (c) 2026 lberwa

	This file is part of CavEX.

	CavEX is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	CavEX is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with CavEX.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/game_state.h"
#include "../platform/thread.h"
#include "../platform/time.h"
#include "net_conn.h"
#include "net_host.h"
#include "identity.h"
#include "net_lan.h"
#include "net_socket.h"
#include "protocol.h"
#include "server_interface.h"
#include "server_out.h"

#define HOST_OUT_QUEUE 8192
/* server_rpc.player_id is 8 bit for now */
#define HOST_MAX_SLOT 255
#define HOST_HANDSHAKE_TIMEOUT_MS 10000u
#define HOST_ANNOUNCE_MS 1000u
#define HOST_PENDING 512

struct host_msg {
	uint16_t target;
	struct client_rpc call;
};

enum conn_state {
	CONN_HANDSHAKE,
	CONN_PLAYING,
};

struct host_conn {
	struct net_conn c;
	uint32_t id;
	enum conn_state state;
	int nslots;
	uint16_t slots[PROTO_MAX_LOCAL_PLAYERS];
	/* players of this connection (local or account), "" = none */
	char profiles[PROTO_MAX_LOCAL_PLAYERS][17];
	char peer[32];
	uint32_t accepted_ms;
	uint32_t rtt_ms;
	bool close_after_flush;
	/* diagnostics: the bytes send() accepted, until a frame is complete */
	struct wire_buf sent_copy;
};

/* a connected socket handed over by another thread (lobby relay) */
struct host_adopt {
	int fd;
	struct net_tls* tls;
	char peer[32];
	size_t preamble_len;
	uint8_t preamble[]; /* sent before anything else */
};

#define HOST_ADOPT_QUEUE 16

/* shared with the server / main thread */
static struct thread host_thread;
static struct thread_channel out_q;
static struct thread_channel adopt_q;
static bool out_q_ready = false;
static volatile bool host_run = false;
static volatile bool host_active = false;
static volatile int remote_players = 0;
static volatile int playing_conns = 0;
/* overlay stats: enqueued only by the server thread, the rest only by the
 * network thread */
static volatile uint32_t msgs_enqueued = 0;
static volatile uint32_t msgs_dispatched = 0;
static volatile int stat_connections = 0;
static volatile uint32_t stat_max_unsent = 0;
static volatile uint32_t stat_max_rtt = 0;
/* is the network thread alive and is the network answering? */
static volatile uint32_t stat_loops = 0, stat_accepted = 0;
static volatile uint32_t stat_announce_ok = 0, stat_announce_fail = 0;

/* Chunk frame self-check (diagnostics for corrupt chunks on the Wii): every
 * chunk frame is decoded again right after encoding, after the copy into the
 * connection's send buffer and in the form send() accepted it. */
static volatile uint32_t chk_ok = 0, chk_bad_encode = 0, chk_bad_copy = 0,
						 chk_sent_ok = 0, chk_bad_sent = 0;

static uint8_t* chk_alloc(void) {
	static uint8_t buf[PROTO_CHUNK_MAX_RAW];
	return buf;
}

static void chk_release(uint8_t* b) {
	(void)b;
}

/* 1: chunk frame that decodes, 0: other frame, -1: corrupt chunk frame */
static int chk_frame(const uint8_t* payload, size_t len, uint8_t type) {
	if(type != PMSG_CLIENT_RPC || len < 1 || payload[0] != CRPC_CHUNK)
		return 0;
	struct wire_reader r;
	wire_reader_init(&r, payload, len);
	struct client_rpc c;
	uint16_t id;
	return proto_read_client_rpc(&r, &c, &id, chk_alloc, chk_release)
			== PROTO_OK
		? 1
		: -1;
}

static int chk_whole_frame(const uint8_t* data, size_t len) {
	uint8_t type;
	const uint8_t* payload;
	size_t payload_len, frame_len;
	if(proto_frame_peek(data, len, &type, &payload, &payload_len, &frame_len)
	   != 1)
		return -1;
	return chk_frame(payload, payload_len, type);
}

static void chk_on_sent(void* ctx, const uint8_t* data, size_t len) {
	struct host_conn* hc = ctx;
	struct wire_buf* b = &hc->sent_copy;
	wire_bytes(b, data, len);
	size_t pos = 0;
	while(1) {
		uint8_t type;
		const uint8_t* payload;
		size_t payload_len, frame_len;
		int res = proto_frame_peek(b->data + pos, b->len - pos, &type,
								   &payload, &payload_len, &frame_len);
		if(res < 0) {
			/* stream itself broken: count once, drop what we have */
			chk_bad_sent++;
			pos = b->len;
			break;
		}
		if(res == 0)
			break;
		int ok = chk_frame(payload, payload_len, type);
		if(ok > 0)
			chk_sent_ok++;
		else if(ok < 0) {
			chk_bad_sent++;
			printf("[net_host] chunk frame corrupt as sent, %u bytes\n",
				   (unsigned)frame_len);
		}
		pos += frame_len;
	}
	memmove(b->data, b->data + pos, b->len - pos);
	b->len -= pos;
}

/* network thread only */
static int listen_fd = NSOCK_INVALID;
static int lan_fd = NSOCK_INVALID;
static uint16_t host_port;
static char host_world[48];
/* account players playing on the host itself (copied at start) */
static char local_profiles[4][17];
static int local_profile_count = 0;
static struct host_conn** conns = NULL;
static int conn_count = 0;
static int conn_cap = 0;
static bool slot_used[HOST_MAX_SLOT + 1];
static uint32_t next_conn_id = 1;
static struct server_rpc pending[HOST_PENDING];
static int pending_head = 0;
static int pending_count = 0;
static ptime_t host_t0;

static uint32_t host_now(void) {
	return (uint32_t)time_diff_ms(host_t0, time_get());
}

static void free_msg(struct host_msg* m) {
	if(m->call.type == CRPC_CHUNK)
		free(m->call.payload.chunk.ids);
	free(m);
}

/* ------------------------------------------------ server inbox (JOIN/LEAVE) */

static void pending_push(const struct server_rpc* call) {
	if(pending_count >= HOST_PENDING)
		return; /* cannot happen with sane slot counts */
	pending[(pending_head + pending_count) % HOST_PENDING] = *call;
	pending_count++;
}

static void pending_flush(void) {
	while(pending_count > 0) {
		if(!svin_local_try_send(&pending[pending_head]))
			return;
		pending_head = (pending_head + 1) % HOST_PENDING;
		pending_count--;
	}
}

/* ------------------------------------------------------------ connections */

static void conn_drop(int index) {
	struct host_conn* hc = conns[index];
	for(int i = 0; i < hc->nslots; i++) {
		slot_used[hc->slots[i]] = false;
		pending_push(&(struct server_rpc) {
			.type = SRPC_PLAYER_LEAVE,
			.player_id = (uint8_t)hc->slots[i],
		});
	}
	if(hc->state == CONN_PLAYING) {
		remote_players -= hc->nslots;
		playing_conns--;
	}
	printf("[net_host] %s disconnected (%s)\n", hc->peer, nsock_last_error());
	net_conn_close(&hc->c);
	wire_free(&hc->sent_copy);
	free(hc);
	conns[index] = conns[--conn_count];
}

static struct host_conn* conn_accept(int fd, const char* peer) {
	if(conn_count >= conn_cap) {
		int cap = conn_cap ? conn_cap * 2 : 8;
		struct host_conn** n = realloc(conns, sizeof(*n) * (size_t)cap);
		if(!n) {
			nsock_close(fd);
			return NULL;
		}
		conns = n;
		conn_cap = cap;
	}
	struct host_conn* hc = calloc(1, sizeof(*hc));
	if(!hc) {
		nsock_close(fd);
		return NULL;
	}
	net_conn_init(&hc->c, fd, host_now());
	wire_init(&hc->sent_copy);
	hc->c.on_sent = chk_on_sent;
	hc->c.on_sent_ctx = hc;
	hc->id = next_conn_id++;
	hc->state = CONN_HANDSHAKE;
	hc->accepted_ms = host_now();
	snprintf(hc->peer, sizeof(hc->peer), "%s", peer);
	conns[conn_count++] = hc;
	printf("[net_host] connection from %s\n", peer);
	return hc;
}

/* sockets handed over through net_host_adopt() */
static void adopt_pending(void) {
	void* p;
	while(tchannel_receive(&adopt_q, &p, false)) {
		struct host_adopt* a = p;
		struct host_conn* hc = conn_accept(a->fd, a->peer);
		if(hc) {
			hc->c.tls = a->tls;
			if(a->preamble_len)
				wire_bytes(&hc->c.out, a->preamble, a->preamble_len);
		} else {
			net_tls_free(a->tls); /* conn_accept closed the socket */
		}
		free(a);
	}
}

static void adopt_discard(void) {
	void* p;
	while(tchannel_receive(&adopt_q, &p, false)) {
		struct host_adopt* a = p;
		net_tls_free(a->tls);
		nsock_close(a->fd);
		free(a);
	}
}

static void conn_reject(struct host_conn* hc, enum proto_reject_reason reason,
						const char* msg) {
	struct proto_reject j = {.reason = (uint8_t)reason};
	strncpy(j.message, msg, sizeof(j.message) - 1);
	size_t f = net_conn_begin(&hc->c, PMSG_REJECT);
	proto_write_reject(&hc->c.out, &j);
	net_conn_end(&hc->c, f);
	hc->close_after_flush = true;
}

static int slot_alloc(void) {
	for(int s = SVOUT_LOCAL_SLOTS; s <= HOST_MAX_SLOT; s++) {
		if(!slot_used[s]) {
			slot_used[s] = true;
			return s;
		}
	}
	return -1;
}

static bool profile_valid(const char* id) {
	if(strlen(id) != 16)
		return false;
	for(int k = 0; k < 16; k++)
		if(!isxdigit((unsigned char)id[k]))
			return false;
	return true;
}

/* is this account player already here (remote or on the host itself)? */
static bool host_profile_taken(const char* id) {
	for(int s = 0; s < local_profile_count; s++)
		if(!strcmp(local_profiles[s], id))
			return true;
	for(int c = 0; c < conn_count; c++) {
		if(conns[c]->state != CONN_PLAYING)
			continue;
		for(int i = 0; i < conns[c]->nslots; i++)
			if(!strcmp(conns[c]->profiles[i], id))
				return true;
	}
	return false;
}

static void conn_hello(struct host_conn* hc, struct wire_reader* r) {
	struct proto_hello h;
	if(!proto_read_hello(r, &h)) {
		conn_reject(hc, PREJECT_BAD_HELLO, "Invalid handshake");
		return;
	}
	if(h.version != PROTO_VERSION) {
		conn_reject(hc, PREJECT_VERSION, "Different game version");
		return;
	}

	/* an account player is in a world only once: not twice through two
	 * consoles, and not while playing on the host itself */
	for(int i = 0; i < h.num_local; i++) {
		if(!profile_valid(h.profile_ids[i]))
			h.profile_ids[i][0] = 0;
		if(!h.profile_ids[i][0])
			continue;
		bool taken = host_profile_taken(h.profile_ids[i]);
		for(int k = 0; k < i && !taken; k++)
			if(!strcmp(h.profile_ids[k], h.profile_ids[i]))
				taken = true;
		if(taken) {
			char msg[64];
			snprintf(msg, sizeof(msg), "%s is already in this world",
					 h.names[i]);
			conn_reject(hc, PREJECT_DENIED, msg);
			return;
		}
	}

	struct proto_welcome w = {.num_local = h.num_local};
	for(int i = 0; i < h.num_local; i++) {
		int slot = slot_alloc();
		if(slot < 0) {
			for(int k = 0; k < i; k++)
				slot_used[w.net_ids[k]] = false;
			conn_reject(hc, PREJECT_FULL, "Server is full");
			return;
		}
		w.net_ids[i] = (uint16_t)slot;
	}

	size_t f = net_conn_begin(&hc->c, PMSG_WELCOME);
	proto_write_welcome(&hc->c.out, &w);
	net_conn_end(&hc->c, f);

	hc->nslots = h.num_local;
	for(int i = 0; i < h.num_local; i++) {
		hc->slots[i] = w.net_ids[i];
		struct server_rpc join = {
			.type = SRPC_PLAYER_JOIN,
			.player_id = (uint8_t)w.net_ids[i],
			.payload.player_join.conn_id = hc->id,
		};
		snprintf(join.payload.player_join.name,
				 sizeof(join.payload.player_join.name), "%s", h.names[i]);
		/* save key: the account player, else the console id (split-screen
		 * partners get a suffix) */
		snprintf(hc->profiles[i], sizeof(hc->profiles[i]), "%s",
				 h.profile_ids[i]);
		if(h.profile_ids[i][0])
			snprintf(join.payload.player_join.key,
					 sizeof(join.payload.player_join.key), "p_%s",
					 h.profile_ids[i]);
		else if(h.console_id[0] && i == 0)
			snprintf(join.payload.player_join.key,
					 sizeof(join.payload.player_join.key), "%s",
					 h.console_id);
		else if(h.console_id[0])
			snprintf(join.payload.player_join.key,
					 sizeof(join.payload.player_join.key), "%.16s_%d",
					 h.console_id, i + 1);
		pending_push(&join);
	}
	hc->state = CONN_PLAYING;
	remote_players += hc->nslots;
	playing_conns++;
	printf("[net_host] %s joined with %d player(s)\n", hc->peer, hc->nslots);
}

static bool conn_owns(const struct host_conn* hc, uint16_t slot) {
	for(int i = 0; i < hc->nslots; i++)
		if(hc->slots[i] == slot)
			return true;
	return false;
}

/* RPCs a remote client must never trigger on the host */
static bool rpc_allowed(enum server_rpc_type type) {
	switch(type) {
		case SRPC_LOAD_WORLD:
		case SRPC_UNLOAD_WORLD:
		case SRPC_TOGGLE_PAUSE:
		case SRPC_SERVER_CONFIG:
		case SRPC_SET_GAMEMODE:
		case SRPC_PLAYER_JOIN:
		case SRPC_PLAYER_LEAVE:
			return false;
		default:
			return true;
	}
}

/* returns false if the connection must be dropped */
static bool conn_frames(struct host_conn* hc) {
	uint8_t type;
	struct wire_reader r;
	int res;
	while((res = net_conn_peek(&hc->c, &type, &r)) == 1) {
		switch(type) {
			case PMSG_HELLO:
				if(hc->state == CONN_HANDSHAKE)
					conn_hello(hc, &r);
				break;
			case PMSG_SERVER_RPC: {
				if(hc->state != CONN_PLAYING)
					break;
				/* JOIN must reach the server before the player's own RPCs */
				if(pending_count > 0)
					return true;
				struct server_rpc call;
				uint16_t net_id;
				if(proto_read_server_rpc(&r, &call, &net_id) != PROTO_OK)
					return false;
				bool ok = rpc_allowed(call.type) && conn_owns(hc, net_id);
				if(call.type == SRPC_LOAD_WORLD)
					string_clear(call.payload.load_world.name);
				if(!ok)
					break;
				call.player_id = (uint8_t)net_id;
				if(!svin_local_try_send(&call))
					return true; /* inbox full: keep the frame, retry */
			} break;
			case PMSG_PING: {
				uint32_t t = wire_get_u32(&r);
				size_t f = net_conn_begin(&hc->c, PMSG_PONG);
				wire_u32(&hc->c.out, t);
				net_conn_end(&hc->c, f);
			} break;
			case PMSG_PONG: /* answer to our keep-alive PING */
				hc->rtt_ms = host_now() - wire_get_u32(&r);
				break;
			case PMSG_BYE:
				net_conn_pop(&hc->c);
				return false;
			default:
				break;
		}
		net_conn_pop(&hc->c);
	}
	return res >= 0;
}

/* ---------------------------------------------------------- server output */

static struct host_conn* conn_by_slot(uint16_t slot) {
	for(int i = 0; i < conn_count; i++)
		if(conns[i]->state == CONN_PLAYING && conn_owns(conns[i], slot))
			return conns[i];
	return NULL;
}

/* append a frame to a send buffer, check chunk frames after the copy */
static void host_append(struct wire_buf* out, const struct wire_buf* frame,
						bool is_chunk) {
	size_t at = out->len;
	wire_bytes(out, frame->data, frame->len);
	if(is_chunk && !out->oom
	   && chk_whole_frame(out->data + at, frame->len) <= 0)
		chk_bad_copy++;
}

static void dispatch_out(void) {
	static struct wire_buf frame;
	void* p;
	for(int k = 0; k < 4096 && tchannel_receive(&out_q, &p, false); k++) {
		struct host_msg* m = p;
		wire_reset(&frame);
		size_t f = proto_frame_begin(&frame, PMSG_CLIENT_RPC);
		uint16_t net_id = m->target;
		bool ok = proto_write_client_rpc(&frame, &m->call, net_id);
		proto_frame_end(&frame, f);

		bool is_chunk = ok && m->call.type == CRPC_CHUNK;
		if(is_chunk) {
			if(chk_whole_frame(frame.data, frame.len) > 0)
				chk_ok++;
			else
				chk_bad_encode++;
		}

		if(ok) {
			if(m->target == SVOUT_BROADCAST) {
				for(int i = 0; i < conn_count; i++)
					if(conns[i]->state == CONN_PLAYING)
						host_append(&conns[i]->c.out, &frame, is_chunk);
			} else {
				struct host_conn* hc = conn_by_slot(m->target);
				if(hc)
					host_append(&hc->c.out, &frame, is_chunk);
			}
		}
		free_msg(m);
		msgs_dispatched++;
	}
}

/* ---------------------------------------------------------------- thread */

static void* host_thread_main(void* arg) {
	(void)arg;
	uint32_t last_announce = 0;
	int* fds = NULL;
	bool* ww = NULL;
	int fds_cap = 0;

	while(host_run) {
		uint32_t now = host_now();

		char peer[32];
		int fd;
		stat_loops++;
		while((fd = nsock_accept(listen_fd, peer, sizeof(peer))) >= 0) {
			stat_accepted++;
			conn_accept(fd, peer);
		}
		adopt_pending();

		pending_flush();

		for(int i = 0; i < conn_count; i++) {
			struct host_conn* hc = conns[i];
			bool alive = net_conn_pump(&hc->c, now);
			if(alive && hc->close_after_flush && !net_conn_want_write(&hc->c))
				alive = false;
			if(alive && !hc->close_after_flush)
				alive = conn_frames(hc);
			if(alive && hc->state == CONN_HANDSHAKE
			   && now - hc->accepted_ms > HOST_HANDSHAKE_TIMEOUT_MS)
				alive = false;
			if(!alive)
				conn_drop(i--);
		}

		dispatch_out();

		uint32_t max_unsent = 0, max_rtt = 0;
		for(int i = 0; i < conn_count; i++) {
			uint32_t u = (uint32_t)net_conn_pending(&conns[i]->c);
			if(u > max_unsent)
				max_unsent = u;
			if(conns[i]->rtt_ms > max_rtt)
				max_rtt = conns[i]->rtt_ms;
		}
		stat_connections = conn_count;
		stat_max_unsent = max_unsent;
		stat_max_rtt = max_rtt;

		if(now - last_announce >= HOST_ANNOUNCE_MS) {
			if(net_lan_announce(lan_fd, host_port, (uint16_t)remote_players,
								host_world, identity_console_id()))
				stat_announce_ok++;
			else
				stat_announce_fail++;
			last_announce = now;
		}

		int n = conn_count + 1;
		if(n > fds_cap) {
			int* nf = realloc(fds, sizeof(*nf) * (size_t)n);
			bool* nw = realloc(ww, sizeof(*nw) * (size_t)n);
			if(nf)
				fds = nf;
			if(nw)
				ww = nw;
			if(nf && nw)
				fds_cap = n;
		}
		if(n <= fds_cap) {
			fds[0] = listen_fd;
			ww[0] = false;
			for(int i = 0; i < conn_count; i++) {
				fds[i + 1] = conns[i]->c.fd;
				ww[i + 1] = net_conn_wait_write(&conns[i]->c);
			}
			nsock_wait(fds, ww, n, 5);
		} else {
			thread_msleep(5);
		}
	}

	/* shutdown: say goodbye, drop everyone, tell the server */
	for(int i = 0; i < conn_count; i++) {
		size_t f = net_conn_begin(&conns[i]->c, PMSG_BYE);
		net_conn_end(&conns[i]->c, f);
		net_conn_pump(&conns[i]->c, host_now());
	}
	while(conn_count > 0)
		conn_drop(conn_count - 1);
	for(int tries = 0; tries < 100 && pending_count > 0; tries++) {
		pending_flush();
		if(pending_count > 0)
			thread_msleep(5);
	}

	void* p;
	while(tchannel_receive(&out_q, &p, false))
		free_msg(p);
	adopt_discard();

	free(fds);
	free(ww);
	nsock_close(listen_fd);
	nsock_close(lan_fd);
	listen_fd = lan_fd = NSOCK_INVALID;
	return NULL;
}

bool net_host_enqueue(uint16_t target, const struct client_rpc* call,
					  bool block) {
	if(!host_active
	   || (target == SVOUT_BROADCAST && playing_conns == 0)) {
		if(call->type == CRPC_CHUNK)
			free(call->payload.chunk.ids);
		return target == SVOUT_BROADCAST;
	}

	struct host_msg* m = malloc(sizeof(*m));
	if(!m) {
		if(call->type == CRPC_CHUNK)
			free(call->payload.chunk.ids);
		return false;
	}
	m->target = target;
	m->call = *call;
	/* never block for real: if the host stops while the queue is full, a
	 * blocking send would hang the server thread forever */
	while(!tchannel_send(&out_q, m, false)) {
		if(!block || !host_run) {
			free_msg(m);
			return false;
		}
		thread_msleep(1);
	}
	msgs_enqueued++;
	return true;
}

bool net_host_start(uint16_t port, const char* world_name) {
	if(host_active)
		return true;

	host_t0 = time_get();
	/* compute (and store) the console id here in the main thread; the
	 * network thread only reads the cached value for the LAN announcement */
	identity_console_id();
	listen_fd = nsock_listen(port);
	if(listen_fd < 0) {
		printf("[net_host] cannot listen on port %u\n", port);
		return false;
	}
	lan_fd = net_lan_announce_open();
	host_port = port;
	strncpy(host_world, world_name ? world_name : "World",
			sizeof(host_world) - 1);
	host_world[sizeof(host_world) - 1] = 0;
	memset(slot_used, 0, sizeof(slot_used));
	pending_head = pending_count = 0;
	local_profile_count = 0;
	for(int s = 0; s < splitscreen_player_count() && s < 4; s++) {
		const char* pid = identity_local_profile(s);
		if(pid)
			snprintf(local_profiles[local_profile_count++],
					 sizeof(local_profiles[0]), "%s", pid);
	}
	remote_players = 0;
	playing_conns = 0;

	if(!out_q_ready) {
		tchannel_init(&out_q, HOST_OUT_QUEUE);
		tchannel_init(&adopt_q, HOST_ADOPT_QUEUE);
		out_q_ready = true;
	}
	adopt_discard(); /* left over from a stop racing an adopt */

	host_run = true;
	host_active = true;
	svout_set_remote(net_host_enqueue);
	/* TLS handshakes need well over the Wii's default 8 KB of stack */
	thread_create_stack(&host_thread, host_thread_main, NULL, 8, NET_THREAD_STACK);
	printf("[net_host] hosting '%s' on port %u\n", host_world, port);
	return true;
}

void net_host_stop(void) {
	if(!host_active)
		return;
	svout_set_remote(NULL);
	host_run = false;
	thread_join(&host_thread);
	host_active = false;
	remote_players = 0;
	playing_conns = 0;
	printf("[net_host] stopped\n");
}

void net_host_get_stats(struct net_host_stats* out) {
	out->active = host_active;
	out->connections = stat_connections;
	out->queued = msgs_enqueued - msgs_dispatched;
	out->max_unsent = stat_max_unsent;
	out->max_rtt_ms = stat_max_rtt;
	out->loops = stat_loops;
	out->accepted = stat_accepted;
	out->announce_ok = stat_announce_ok;
	out->announce_fail = stat_announce_fail;
	out->listen_fd = listen_fd;
	out->lan_fd = lan_fd;
	out->chk_ok = chk_ok;
	out->chk_bad_encode = chk_bad_encode;
	out->chk_bad_copy = chk_bad_copy;
	out->chk_sent_ok = chk_sent_ok;
	out->chk_bad_sent = chk_bad_sent;
	nsock_udp_broadcast_info(&out->lan_err, &out->lan_err_subnet,
							 &out->lan_via);
}

bool net_host_running(void) {
	return host_active;
}

int net_host_remote_players(void) {
	return remote_players;
}

const char* net_host_world(void) {
	return host_world;
}

static volatile bool host_friends = false;

void net_host_set_friends(bool open) {
	host_friends = open;
}

bool net_host_friends(void) {
	return host_friends;
}

bool net_host_adopt(int fd, struct net_tls* tls, const char* peer,
					const void* preamble, size_t preamble_len) {
	if(!host_run || !out_q_ready) {
		net_tls_free(tls);
		nsock_close(fd);
		return false;
	}
	struct host_adopt* a = malloc(sizeof(*a) + preamble_len);
	if(!a) {
		net_tls_free(tls);
		nsock_close(fd);
		return false;
	}
	a->fd = fd;
	a->tls = tls;
	snprintf(a->peer, sizeof(a->peer), "%s", peer ? peer : "relay");
	a->preamble_len = preamble ? preamble_len : 0;
	if(a->preamble_len)
		memcpy(a->preamble, preamble, preamble_len);
	if(!tchannel_send(&adopt_q, a, false)) {
		net_tls_free(tls);
		nsock_close(fd);
		free(a);
		return false;
	}
	return true;
}
