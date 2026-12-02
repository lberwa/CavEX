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

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/game_state.h"
#include "../platform/thread.h"
#include "../platform/time.h"
#include "identity.h"
#include "lobby_client.h"
#include "net_conn.h"
#include "net_host.h"
#include "net_socket.h"
#include "protocol.h"

#define LOBBYC_QUEUE 64
#define LOBBYC_LOGIN_TIMEOUT_MS 10000u
#define LOBBYC_RETRY_MS 15000u
/* the lobby said no (id taken, old game): do not hammer it */
#define LOBBYC_RETRY_REJECTED_MS 300000u

/* main thread -> network thread */
enum lobby_cmd_type {
	CMD_SEARCH,
	CMD_REQUEST,
	CMD_RESPOND,
	CMD_REMOVE,
	CMD_SET_NAME,
	CMD_HOST_START, /* arg = world, players */
	CMD_HOST_STOP,
	CMD_JOIN, /* arg = host id */
};

struct lobby_cmd {
	enum lobby_cmd_type type;
	char arg[48];
	bool accept;
	uint16_t players;
};

/* network thread -> main thread */
enum lobby_event_type {
	EV_ONLINE,
	EV_FAILED, /* text = reason, rejected = do not retry soon */
	EV_FRIENDS,
	EV_REQUESTS,
	EV_SEARCH,
	EV_NOTICE,
	EV_JOIN_SESSION, /* session, text = host name */
	EV_JOIN_FAIL,    /* text = reason */
};

struct lobby_event {
	enum lobby_event_type type;
	bool rejected;
	uint32_t session;
	char text[96];
	struct lobby_list list;
};

static struct thread net_thread;
static struct thread_channel cmd_q, ev_q;
static bool queues_ready = false;
static volatile bool thread_run = false;
static volatile bool thread_done = true;
/* the thread sits in the blocking connect (cannot be joined quickly) */
static volatile bool thread_connecting = false;
static bool thread_started = false;

/* copied before the thread starts (config / identity are not thread safe) */
static char t_host[64];
static uint16_t t_port;
static char t_id[IDENTITY_ID_LEN + 1];
static char t_secret[IDENTITY_SECRET_LEN + 1];
static char t_name[LOBBY_NAME_LEN + 1];

/* main thread state */
static enum lobby_client_state state = LOBBYC_OFF;
static char status[96] = "Offline";
static struct lobby_list friends, requests, search_results;
static uint32_t version = 0;
static char notice[96];
static ptime_t t0;
static bool t0_set = false;
static uint32_t next_try_ms = 0;
static char active_server[64];
static char sent_name[LOBBY_NAME_LEN + 1];
/* what the lobby currently knows about our hosting */
static bool host_announced = false;
static char host_announced_world[48];
static uint16_t host_announced_players;
/* join: 0 nothing / waiting, 1 session ready, -1 failed */
static int join_result = 0;
static bool join_waiting = false;
static uint32_t join_session;
static char join_text[96];

static uint32_t now_ms(void) {
	if(!t0_set) {
		t0 = time_get();
		t0_set = true;
	}
	return (uint32_t)time_diff_ms(t0, time_get());
}

/* ---------------------------------------------------- network thread */

static void post_session(enum lobby_event_type type, const char* text,
						 uint32_t session) {
	struct lobby_event* e = malloc(sizeof(*e));
	if(!e)
		return;
	e->type = type;
	e->rejected = false;
	e->session = session;
	snprintf(e->text, sizeof(e->text), "%s", text ? text : "");
	e->list.count = 0;
	if(!tchannel_send(&ev_q, e, false))
		free(e);
}

static void post(enum lobby_event_type type, const char* text, bool rejected,
				 const struct lobby_list* list) {
	struct lobby_event* e = malloc(sizeof(*e));
	if(!e)
		return;
	e->type = type;
	e->rejected = rejected;
	e->session = 0;
	snprintf(e->text, sizeof(e->text), "%s", text ? text : "");
	if(list)
		e->list = *list;
	else
		e->list.count = 0;
	/* never block the network thread on a slow game */
	if(!tchannel_send(&ev_q, e, false))
		free(e);
}

static void send_cmd_frame(struct net_conn* c, const struct lobby_cmd* cmd) {
	size_t f;
	switch(cmd->type) {
		case CMD_SEARCH:
			f = net_conn_begin(c, (enum proto_msg)LMSG_SEARCH);
			lobby_write_text(&c->out, cmd->arg);
			break;
		case CMD_REQUEST:
			f = net_conn_begin(c, (enum proto_msg)LMSG_FRIEND_REQUEST);
			lobby_write_id(&c->out, cmd->arg);
			break;
		case CMD_RESPOND:
			f = net_conn_begin(c, (enum proto_msg)LMSG_FRIEND_RESPOND);
			lobby_write_respond(&c->out, cmd->arg, cmd->accept);
			break;
		case CMD_REMOVE:
			f = net_conn_begin(c, (enum proto_msg)LMSG_FRIEND_REMOVE);
			lobby_write_id(&c->out, cmd->arg);
			break;
		case CMD_SET_NAME:
			f = net_conn_begin(c, (enum proto_msg)LMSG_SET_NAME);
			lobby_write_text(&c->out, cmd->arg);
			break;
		case CMD_HOST_START:
			f = net_conn_begin(c, (enum proto_msg)LMSG_HOST_START);
			lobby_write_host_start(&c->out, cmd->arg, cmd->players,
								   PROTO_VERSION);
			break;
		case CMD_HOST_STOP:
			f = net_conn_begin(c, (enum proto_msg)LMSG_HOST_STOP);
			break;
		case CMD_JOIN:
			f = net_conn_begin(c, (enum proto_msg)LMSG_JOIN);
			lobby_write_id(&c->out, cmd->arg);
			break;
		default: return;
	}
	net_conn_end(c, f);
}

/* host side: a friend wants in. Open a second connection to the lobby,
 * attach it to the session and give it to net_host, which then sees the
 * friend like any accepted LAN client. */
static void open_relay_for_host(uint32_t session, const char* friend_name) {
	/* only worlds opened to friends take relayed players */
	if(!net_host_running() || !net_host_friends())
		return;
	int fd = nsock_connect(t_host, t_port);
	if(fd < 0) {
		printf("[lobby] relay for %s failed: %s\n", friend_name,
			   nsock_last_error());
		return;
	}
	struct wire_buf b;
	wire_init(&b);
	size_t f = proto_frame_begin(&b, (enum proto_msg)LMSG_RELAY_ATTACH);
	lobby_write_attach(&b, session, LOBBY_ROLE_HOST, t_id, t_secret);
	proto_frame_end(&b, f);
	char peer[32];
	snprintf(peer, sizeof(peer), "relay:%.24s", friend_name);
	if(b.oom)
		nsock_close(fd);
	else
		net_host_adopt(fd, peer, b.data, b.len);
	wire_free(&b);
}

/* false if the connection must be closed; reason/rejected set then */
static bool handle_frames(struct net_conn* c, bool* online, char* reason,
						  size_t reason_size, bool* rejected) {
	uint8_t type;
	struct wire_reader r;
	int res;
	static struct lobby_list list; /* network thread only */
	while((res = net_conn_peek(c, &type, &r)) == 1) {
		switch(type) {
			case LMSG_LOGIN_OK:
				*online = true;
				post(EV_ONLINE, NULL, false, NULL);
				break;
			case LMSG_LOGIN_FAIL:
				lobby_read_text(&r, reason, reason_size);
				*rejected = true;
				net_conn_pop(c);
				return false;
			case LMSG_FRIENDS:
				if(lobby_read_list(&r, &list))
					post(EV_FRIENDS, NULL, false, &list);
				break;
			case LMSG_REQUESTS:
				if(lobby_read_list(&r, &list))
					post(EV_REQUESTS, NULL, false, &list);
				break;
			case LMSG_SEARCH_RESULT:
				if(lobby_read_list(&r, &list))
					post(EV_SEARCH, NULL, false, &list);
				break;
			case LMSG_NOTICE: {
				char text[96];
				if(lobby_read_text(&r, text, sizeof(text)))
					post(EV_NOTICE, text, false, NULL);
			} break;
			case LMSG_JOIN_SESSION: {
				uint32_t session;
				char name[LOBBY_NAME_LEN + 1];
				if(lobby_read_session(&r, &session, name, sizeof(name)))
					post_session(EV_JOIN_SESSION, name, session);
			} break;
			case LMSG_JOIN_FAIL: {
				char text[96];
				if(lobby_read_text(&r, text, sizeof(text)))
					post_session(EV_JOIN_FAIL, text, 0);
			} break;
			case LMSG_RELAY_OPEN: {
				uint32_t session;
				char name[LOBBY_NAME_LEN + 1];
				if(lobby_read_session(&r, &session, name, sizeof(name)))
					open_relay_for_host(session, name);
			} break;
			case PMSG_PING: {
				uint32_t t = wire_get_u32(&r);
				size_t f = net_conn_begin(c, PMSG_PONG);
				wire_u32(&c->out, t);
				net_conn_end(c, f);
			} break;
			default: break; /* PONG and anything newer */
		}
		net_conn_pop(c);
	}
	if(res < 0) {
		snprintf(reason, reason_size, "Corrupt data from the lobby");
		return false;
	}
	return true;
}

static void* lobby_thread_main(void* arg) {
	(void)arg;
	ptime_t start_time = time_get();
#define T_NOW() ((uint32_t)time_diff_ms(start_time, time_get()))

	thread_connecting = true;
	int fd = nsock_connect(t_host, t_port);
	thread_connecting = false;
	if(fd < 0) {
		char msg[96];
		snprintf(msg, sizeof(msg), "Lobby unreachable: %s", nsock_last_error());
		post(EV_FAILED, msg, false, NULL);
		thread_done = true;
		return NULL;
	}

	struct net_conn c;
	net_conn_init(&c, fd, T_NOW());
	size_t f = net_conn_begin(&c, (enum proto_msg)LMSG_LOGIN);
	lobby_write_login(&c.out, t_id, t_secret, t_name);
	net_conn_end(&c, f);

	bool online = false, rejected = false;
	char reason[96] = "";
	uint32_t login_start = T_NOW();
	while(thread_run) {
		uint32_t now = T_NOW();
		/* frames that came in together with a close still count */
		bool alive = net_conn_pump(&c, now);
		if(!handle_frames(&c, &online, reason, sizeof(reason), &rejected))
			alive = false;
		if(!alive)
			break;
		if(!online && now - login_start > LOBBYC_LOGIN_TIMEOUT_MS) {
			snprintf(reason, sizeof(reason), "The lobby does not answer");
			break;
		}
		void* p;
		while(online && tchannel_receive(&cmd_q, &p, false)) {
			send_cmd_frame(&c, p);
			free(p);
		}
		int fds[1] = {c.fd};
		bool ww[1] = {net_conn_want_write(&c)};
		nsock_wait(fds, ww, 1, 20);
	}
	net_conn_close(&c);

	if(thread_run) {
		if(!reason[0])
			snprintf(reason, sizeof(reason), "Lost the lobby connection");
		post(EV_FAILED, reason, rejected, NULL);
	}
	thread_done = true;
	return NULL;
#undef T_NOW
}

/* ---------------------------------------------------- main thread */

static void drain_cmds(void) {
	void* p;
	while(tchannel_receive(&cmd_q, &p, false))
		free(p);
}

/* "host[:port]" -> t_host / t_port; false if empty */
static bool parse_server(const char* s) {
	snprintf(t_host, sizeof(t_host), "%s", s ? s : "");
	t_port = LOBBY_DEFAULT_PORT;
	char* colon = strrchr(t_host, ':');
	if(colon) {
		*colon = 0;
		int p = atoi(colon + 1);
		if(p > 0 && p < 65536)
			t_port = (uint16_t)p;
	}
	return t_host[0] != 0;
}

static const char* configured_server(void) {
	const char* env = getenv("CAVEX_LOBBY");
	if(env)
		return env;
	return gstate.settings.lobby_server;
}

static void reset_lists(void) {
	friends.count = requests.count = search_results.count = 0;
	version++;
}

static void start_thread(void) {
	snprintf(t_id, sizeof(t_id), "%s", identity_console_id());
	snprintf(t_secret, sizeof(t_secret), "%s", identity_secret());
	identity_player_name(t_name, sizeof(t_name));
	snprintf(sent_name, sizeof(sent_name), "%s", t_name);

	if(!queues_ready) {
		tchannel_init(&cmd_q, LOBBYC_QUEUE);
		tchannel_init(&ev_q, LOBBYC_QUEUE);
		queues_ready = true;
	}
	drain_cmds();
	state = LOBBYC_CONNECTING;
	snprintf(status, sizeof(status), "Connecting to the lobby ...");
	thread_done = false;
	thread_run = true;
	thread_started = true;
	thread_create(&net_thread, lobby_thread_main, NULL, 10);
}

/* only call once thread_done is set (or to wait for it) */
static void join_thread(void) {
	if(!thread_started)
		return;
	thread_run = false;
	thread_join(&net_thread);
	thread_started = false;
}

static void handle_event(struct lobby_event* e) {
	switch(e->type) {
		case EV_ONLINE: {
			char tag[5];
			lobby_tag_of(t_id, tag);
			state = LOBBYC_ONLINE;
			host_announced = false; /* a new connection knows nothing yet */
			snprintf(status, sizeof(status), "Online as %s #%s", t_name, tag);
		} break;
		case EV_FAILED:
			state = LOBBYC_FAILED;
			snprintf(status, sizeof(status), "%s", e->text);
			next_try_ms = now_ms()
				+ (e->rejected ? LOBBYC_RETRY_REJECTED_MS : LOBBYC_RETRY_MS);
			reset_lists();
			host_announced = false;
			if(join_waiting) {
				join_waiting = false;
				join_result = -1;
				snprintf(join_text, sizeof(join_text), "%s", e->text);
			}
			break;
		case EV_JOIN_SESSION:
			if(join_waiting) {
				join_waiting = false;
				join_result = 1;
				join_session = e->session;
				snprintf(join_text, sizeof(join_text), "%s", e->text);
			}
			break;
		case EV_JOIN_FAIL:
			if(join_waiting) {
				join_waiting = false;
				join_result = -1;
				snprintf(join_text, sizeof(join_text), "%s", e->text);
			}
			break;
		case EV_FRIENDS:
			friends = e->list;
			version++;
			break;
		case EV_REQUESTS:
			requests = e->list;
			version++;
			break;
		case EV_SEARCH:
			search_results = e->list;
			version++;
			break;
		case EV_NOTICE:
			snprintf(notice, sizeof(notice), "%s", e->text);
			break;
	}
}

void lobby_client_update(void) {
	uint32_t now = now_ms();

	if(queues_ready) {
		void* p;
		for(int k = 0; k < 16 && tchannel_receive(&ev_q, &p, false); k++) {
			handle_event(p);
			free(p);
		}
	}

	const char* server = configured_server();
	bool want = gstate.network && server[0];

	/* server address changed in the settings: reconnect */
	if(thread_started && strcmp(active_server, server)) {
		if(thread_connecting)
			return; /* wait until the connect returns */
		join_thread();
		state = LOBBYC_OFF;
		reset_lists();
		next_try_ms = now;
	}

	if(thread_started && thread_done) {
		join_thread();
		if(state != LOBBYC_FAILED) {
			state = LOBBYC_FAILED;
			next_try_ms = now + LOBBYC_RETRY_MS;
		}
	}

	if(!want) {
		if(!thread_started) {
			state = LOBBYC_OFF;
			snprintf(status, sizeof(status),
					 server[0] ? "Waiting for network ..." : "Online play is off");
		}
		return;
	}

	if(!thread_started && (int32_t)(now - next_try_ms) >= 0) {
		snprintf(active_server, sizeof(active_server), "%s", server);
		if(parse_server(server))
			start_thread();
	}

	/* tell the lobby (and with it our friends) what we host */
	if(state == LOBBYC_ONLINE) {
		bool hosting = net_host_running() && net_host_friends();
		uint16_t players = (uint16_t)(net_host_remote_players() + 1);
		if(hosting
		   && (!host_announced || players != host_announced_players
			   || strcmp(host_announced_world, net_host_world()))) {
			struct lobby_cmd* c = calloc(1, sizeof(*c));
			if(c) {
				c->type = CMD_HOST_START;
				snprintf(c->arg, sizeof(c->arg), "%s", net_host_world());
				c->players = players;
				if(tchannel_send(&cmd_q, c, false)) {
					host_announced = true;
					host_announced_players = players;
					snprintf(host_announced_world,
							 sizeof(host_announced_world), "%s", c->arg);
				} else {
					free(c);
				}
			}
		} else if(!hosting && host_announced) {
			struct lobby_cmd* c = calloc(1, sizeof(*c));
			if(c) {
				c->type = CMD_HOST_STOP;
				if(tchannel_send(&cmd_q, c, false))
					host_announced = false;
				else
					free(c);
			}
		}
	}

	/* the player renamed themselves in the settings */
	if(state == LOBBYC_ONLINE) {
		char name[LOBBY_NAME_LEN + 1];
		identity_player_name(name, sizeof(name));
		if(strcmp(name, sent_name)) {
			snprintf(sent_name, sizeof(sent_name), "%s", name);
			snprintf(t_name, sizeof(t_name), "%s", name);
			struct lobby_cmd* c = calloc(1, sizeof(*c));
			if(c) {
				c->type = CMD_SET_NAME;
				snprintf(c->arg, sizeof(c->arg), "%s", name);
				if(!tchannel_send(&cmd_q, c, false))
					free(c);
			}
			char tag[5];
			lobby_tag_of(t_id, tag);
			snprintf(status, sizeof(status), "Online as %s #%s", t_name, tag);
		}
	}
}

void lobby_client_shutdown(void) {
	if(!thread_started)
		return;
	/* a connect that hangs (DNS, unreachable host) must not keep the game
	 * from exiting; the process ends anyway */
	if(thread_connecting) {
		thread_run = false;
		return;
	}
	join_thread();
}

enum lobby_client_state lobby_client_state(void) {
	return state;
}

const char* lobby_client_status(void) {
	return status;
}

uint32_t lobby_client_version(void) {
	return version;
}

const struct lobby_list* lobby_client_friends(void) {
	return &friends;
}

const struct lobby_list* lobby_client_requests(void) {
	return &requests;
}

const struct lobby_list* lobby_client_search_results(void) {
	return &search_results;
}

bool lobby_client_is_friend(const char* id) {
	for(int i = 0; i < friends.count; i++)
		if(!strcmp(friends.entries[i].id, id))
			return true;
	return false;
}

bool lobby_client_take_notice(char* out, size_t size) {
	if(!notice[0])
		return false;
	snprintf(out, size, "%s", notice);
	notice[0] = 0;
	return true;
}

static void queue_cmd(enum lobby_cmd_type type, const char* arg, bool accept) {
	if(state != LOBBYC_ONLINE || !queues_ready)
		return;
	struct lobby_cmd* c = calloc(1, sizeof(*c));
	if(!c)
		return;
	c->type = type;
	c->accept = accept;
	snprintf(c->arg, sizeof(c->arg), "%s", arg ? arg : "");
	if(!tchannel_send(&cmd_q, c, false))
		free(c);
}

void lobby_client_search(const char* query) {
	queue_cmd(CMD_SEARCH, query, false);
}

void lobby_client_request(const char* id) {
	queue_cmd(CMD_REQUEST, id, false);
}

void lobby_client_respond(const char* id, bool accept) {
	queue_cmd(CMD_RESPOND, id, accept);
}

void lobby_client_remove(const char* id) {
	queue_cmd(CMD_REMOVE, id, false);
}

bool lobby_client_join(const char* host_id) {
	join_result = 0;
	join_waiting = false;
	if(state != LOBBYC_ONLINE) {
		join_result = -1;
		snprintf(join_text, sizeof(join_text), "Not connected to the lobby");
		return false;
	}
	join_waiting = true;
	queue_cmd(CMD_JOIN, host_id, false);
	return true;
}

int lobby_client_join_poll(uint32_t* session, char* text, size_t size) {
	int r = join_result;
	if(r != 0) {
		if(session)
			*session = join_session;
		if(text)
			snprintf(text, size, "%s", join_text);
		join_result = 0;
	}
	return r;
}

void lobby_client_join_cancel(void) {
	join_waiting = false;
	join_result = 0;
}

void lobby_client_endpoint(char* host, size_t size, uint16_t* port) {
	snprintf(host, size, "%s", t_host);
	*port = t_port;
}

void lobby_tag_of(const char* id, char out[5]) {
	int i = 0;
	for(; i < 4 && id && id[i]; i++)
		out[i] = (char)toupper((unsigned char)id[i]);
	out[i] = 0;
}
