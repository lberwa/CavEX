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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/thread.h"
#include "../platform/time.h"
#include "../version.h"
#include "../game/game_state.h"
#include "client_interface.h"
#include "net_client.h"
#include "identity.h"
#include "lobby_proto.h"
#include "net_conn.h"
#include "net_socket.h"
#include "protocol.h"
#include "server_interface.h"
#include "server_out.h"

#define CLIENT_OUT_QUEUE 1024
#define CLIENT_CONNECT_TIMEOUT_MS 10000u

static struct thread client_thread;
static struct thread_channel out_q;
static bool out_q_ready = false;
static volatile bool client_run = false;
static volatile enum net_client_state state = NETC_IDLE;
static char error_text[96];

/* network thread only */
static char server_host[64];
static uint16_t server_port;
static int local_count;
static uint16_t net_ids[PROTO_MAX_LOCAL_PLAYERS];
/* relay through the lobby: session != 0; credentials copied in the main
 * thread (identity is not thread safe) */
static uint32_t relay_session;
static char relay_id[IDENTITY_ID_LEN + 1];
static char relay_secret[IDENTITY_SECRET_LEN + 1];
static ptime_t client_t0;

static uint32_t client_now(void) {
	return (uint32_t)time_diff_ms(client_t0, time_get());
}

static void set_error(const char* msg) {
	strncpy(error_text, msg, sizeof(error_text) - 1);
	error_text[sizeof(error_text) - 1] = 0;
}

/* server slot -> local split-screen slot (0xFF = not one of ours) */
static uint8_t map_slot(uint16_t slot) {
	for(int i = 0; i < local_count; i++)
		if(net_ids[i] == slot)
			return (uint8_t)i;
	return 0xFF;
}

/* ---------------------------------------------------- game -> network */

static bool client_redirect(const struct server_rpc* call, bool block) {
	if(!client_run)
		return false;
	struct server_rpc* m = malloc(sizeof(*m));
	if(!m)
		return false;
	*m = *call;
	while(!tchannel_send(&out_q, m, false)) {
		if(!block || !client_run) {
			free(m);
			return false;
		}
		thread_msleep(1);
	}
	return true;
}

static void client_flush_out(struct net_conn* c) {
	void* p;
	for(int k = 0; k < 512 && tchannel_receive(&out_q, &p, false); k++) {
		struct server_rpc* call = p;
#ifdef SPLITSCREEN
		uint8_t local = call->player_id;
#else
		uint8_t local = 0;
#endif
		/* a local split-screen target becomes its server slot */
		if(call->type == SRPC_PLAYER_ATTACK
		   && !call->payload.player_attack.by_slot) {
			uint8_t t = call->payload.player_attack.target_player_id;
			call->payload.player_attack.target_player_id
				= t < local_count ? (uint8_t)net_ids[t] : 0xFF;
			call->payload.player_attack.by_slot = true;
		}
		if(local < local_count) {
			size_t f = net_conn_begin(c, PMSG_SERVER_RPC);
			if(!proto_write_server_rpc(&c->out, call, net_ids[local]))
				c->out.len = f; /* not sendable (internal type) */
			else
				net_conn_end(c, f);
		}
		free(call);
	}
}

/* ---------------------------------------------------- network -> game */

/* chunk flow control: imported is only written by the main thread, acked
 * only by the network thread -> no lock needed */
static volatile uint32_t chunks_imported = 0;
static uint32_t chunks_acked = 0;
static uint32_t chunk_base = 0; /* imported count when this session began */

void net_client_chunk_imported(void) {
	chunks_imported++;
}

static volatile struct net_client_stats stats;

void net_client_get_stats(struct net_client_stats* out) {
	out->active = net_client_active();
	out->rtt_ms = stats.rtt_ms;
	out->recv_backlog = stats.recv_backlog;
	out->send_backlog = stats.send_backlog;
	out->chunks_received = stats.chunks_received;
	out->chunks_imported = chunks_imported - chunk_base;
	out->inbox_full = stats.inbox_full;
}

static void client_send_acks(struct net_conn* c) {
	uint32_t done = chunks_imported;
	uint32_t n = done - chunks_acked;
	if(n == 0)
		return;
	if(n > 0xFFFF)
		n = 0xFFFF;
	struct server_rpc ack = {
		.type = SRPC_CHUNK_ACK,
		.payload.chunk_ack.count = (uint16_t)n,
	};
	size_t f = net_conn_begin(c, PMSG_SERVER_RPC);
	proto_write_server_rpc(&c->out, &ack, net_ids[0]);
	net_conn_end(c, f);
	chunks_acked += n;
}

static bool have_pending = false;
static struct client_rpc pending_call;

static void client_fix_ids(struct client_rpc* call, uint16_t net_id) {
#ifdef SPLITSCREEN
	call->player_id = net_id == SVOUT_BROADCAST ? 0 : map_slot(net_id);
	if(call->player_id == 0xFF)
		call->player_id = 0;
#else
	(void)net_id;
#endif
	if(call->type == CRPC_SET_BLOCK)
		call->payload.set_block.placement_player_id
			= map_slot(call->payload.set_block.placement_player_id);
}

/* returns false if the connection must be closed */
static bool client_frames(struct net_conn* c) {
	if(have_pending) {
		if(!clin_rpc_try_send(&pending_call))
			return true;
		have_pending = false;
	}

	uint8_t type;
	struct wire_reader r;
	int res;
	while((res = net_conn_peek(c, &type, &r)) == 1) {
		switch(type) {
			case PMSG_WELCOME: {
				struct proto_welcome w;
				if(!proto_read_welcome(&r, &w) || w.num_local != local_count) {
					set_error("Invalid answer from server");
					return false;
				}
				memcpy(net_ids, w.net_ids, sizeof(net_ids));
				clin_settings_invalidate();
				svin_set_redirect(client_redirect);
				state = NETC_PLAYING;
				printf("[net_client] joined %s:%u\n", server_host, server_port);
			} break;
			case PMSG_REJECT: {
				struct proto_reject j;
				proto_read_reject(&r, &j);
				set_error(j.message[0] ? j.message : "Rejected by server");
				return false;
			}
			case PMSG_CLIENT_RPC: {
				if(state != NETC_PLAYING)
					break;
				struct client_rpc call;
				uint16_t net_id;
				enum proto_result pr = proto_read_client_rpc(
					&r, &call, &net_id, clin_chunk_buf_take,
					clin_chunk_buf_return);
				if(pr == PROTO_RETRY)
					return true; /* chunk pool empty: keep the frame */
				if(pr == PROTO_ERROR) {
					set_error("Corrupt data from server");
					return false;
				}
				client_fix_ids(&call, net_id);
				if(call.type == CRPC_CHUNK)
					stats.chunks_received++;
				net_conn_pop(c);
				if(!clin_rpc_try_send(&call)) {
					pending_call = call;
					have_pending = true;
					stats.inbox_full++;
					return true;
				}
				continue; /* already popped */
			}
			case PMSG_PING: {
				uint32_t t = wire_get_u32(&r);
				size_t f = net_conn_begin(c, PMSG_PONG);
				wire_u32(&c->out, t);
				net_conn_end(c, f);
			} break;
			case PMSG_PONG: /* answer to our own keep-alive PING */
				stats.rtt_ms = client_now() - wire_get_u32(&r);
				break;
			case PMSG_BYE:
				set_error("Server closed the connection");
				return false;
			default:
				break;
		}
		net_conn_pop(c);
	}
	if(res < 0)
		set_error("Corrupt data from server");
	return res >= 0;
}

static void* client_thread_main(void* arg) {
	(void)arg;
	client_t0 = time_get();

	int fd = nsock_connect(server_host, server_port);
	if(fd < 0) {
		char msg[96];
		snprintf(msg, sizeof(msg), "Cannot connect: %s", nsock_last_error());
		set_error(msg);
		state = NETC_FAILED;
		return NULL;
	}

	struct net_conn c;
	net_conn_init(&c, fd, client_now());

	/* relay: TLS to the lobby; the lobby reads this one frame, everything
	 * after it goes unchanged to the host */
	if(relay_session) {
		c.tls = net_tls_client(fd, server_host);
		if(!c.tls) {
			set_error(net_tls_last_error());
			net_conn_close(&c);
			state = NETC_FAILED;
			return NULL;
		}
		size_t af = net_conn_begin(&c, (enum proto_msg)LMSG_RELAY_ATTACH);
		lobby_write_attach(&c.out, relay_session, LOBBY_ROLE_CLIENT, relay_id,
						   relay_secret);
		net_conn_end(&c, af);
	}

	struct proto_hello h;
	memset(&h, 0, sizeof(h));
	h.version = PROTO_VERSION;
	snprintf(h.game_version, sizeof(h.game_version), "%i.%i.%i_f%i",
			 VERSION_MAJOR, VERSION_MINOR, VERSION_PATCH, VERSION_FORK);
	h.num_local = (uint8_t)local_count;
	snprintf(h.console_id, sizeof(h.console_id), "%s", identity_console_id());
	/* identity: the console's player name, split-screen partners get a
	 * suffix so every player has its own save file on the host */
	for(int i = 0; i < local_count; i++) {
		identity_local_name(i, h.names[i], sizeof(h.names[i]));
		/* account players are saved on the host under their player id */
		const char* pid = identity_local_profile(i);
		snprintf(h.profile_ids[i], sizeof(h.profile_ids[i]), "%s",
				 pid ? pid : "");
	}
	size_t f = net_conn_begin(&c, PMSG_HELLO);
	proto_write_hello(&c.out, &h);
	net_conn_end(&c, f);

	uint32_t start = client_now();
	while(client_run) {
		uint32_t now = client_now();
		bool alive = net_conn_pump(&c, now) && client_frames(&c);
		if(alive && state == NETC_CONNECTING
		   && now - start > CLIENT_CONNECT_TIMEOUT_MS) {
			set_error("Server does not answer");
			alive = false;
		}
		if(!alive) {
			if(!error_text[0] && net_conn_tls_error(&c)[0])
				set_error(net_conn_tls_error(&c));
			if(!error_text[0]) {
				char msg[96];
				snprintf(msg, sizeof(msg), "Connection lost: %s",
						 nsock_last_error());
				set_error(msg);
			}
			break;
		}
		if(state == NETC_PLAYING) {
			client_flush_out(&c);
			client_send_acks(&c);
		}
		stats.recv_backlog = (uint32_t)(c.in.len - c.in_pos);
		stats.send_backlog = (uint32_t)net_conn_pending(&c);

		int fds[1] = {c.fd};
		bool ww[1] = {net_conn_wait_write(&c)};
		nsock_wait(fds, ww, 1, 5);
	}

	svin_set_redirect(NULL);
	if(!c.closed) {
		f = net_conn_begin(&c, PMSG_BYE);
		net_conn_end(&c, f);
		net_conn_pump(&c, client_now());
	}
	net_conn_close(&c);

	if(have_pending && pending_call.type == CRPC_CHUNK)
		clin_chunk_buf_return(pending_call.payload.chunk.ids);
	have_pending = false;
	void* p;
	while(tchannel_receive(&out_q, &p, false))
		free(p);

	if(client_run)
		state = state == NETC_PLAYING ? NETC_CLOSED : NETC_FAILED;
	return NULL;
}

static bool client_start(const char* host, uint16_t port, int num_local,
						 uint32_t session);

bool net_client_start_relay(const char* host, uint16_t port, uint32_t session,
							int num_local) {
	return client_start(host, port, num_local, session);
}

bool net_client_start(const char* host, uint16_t port, int num_local) {
	return client_start(host, port, num_local, 0);
}

static bool client_start(const char* host, uint16_t port, int num_local,
						 uint32_t session) {
	if(client_run)
		net_client_stop();
	relay_session = session;
	if(session) {
		snprintf(relay_id, sizeof(relay_id), "%s", identity_console_id());
		snprintf(relay_secret, sizeof(relay_secret), "%s", identity_secret());
	}
	if(num_local < 1)
		num_local = 1;
	if(num_local > PROTO_MAX_LOCAL_PLAYERS)
		num_local = PROTO_MAX_LOCAL_PLAYERS;

	strncpy(server_host, host, sizeof(server_host) - 1);
	server_host[sizeof(server_host) - 1] = 0;
	server_port = port;
	local_count = num_local;
	error_text[0] = 0;
	have_pending = false;
	stats.rtt_ms = 0;
	stats.chunks_received = 0;
	stats.inbox_full = 0;
	chunks_acked = chunks_imported; /* fresh window for the new server */
	chunk_base = chunks_imported;

	if(!out_q_ready) {
		tchannel_init(&out_q, CLIENT_OUT_QUEUE);
		out_q_ready = true;
	}

	state = NETC_CONNECTING;
	client_run = true;
	/* TLS handshakes need well over the Wii's default 8 KB of stack */
	thread_create_stack(&client_thread, client_thread_main, NULL, 8, NET_THREAD_STACK);
	return true;
}

void net_client_stop(void) {
	if(!client_run && state == NETC_IDLE)
		return;
	client_run = false;
	thread_join(&client_thread);
	svin_set_redirect(NULL);
	state = NETC_IDLE;
}

enum net_client_state net_client_state(void) {
	return state;
}

const char* net_client_error(void) {
	return error_text;
}

uint8_t net_client_local_index(uint16_t slot) {
	return map_slot(slot);
}

bool net_client_active(void) {
	return client_run && state == NETC_PLAYING;
}
