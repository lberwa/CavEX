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
#include "net_time.h"
#include "net_tls.h"
#include "players.h"
#include "protocol.h"

#define LOBBYC_QUEUE 64
#define LOBBYC_LOGIN_TIMEOUT_MS 10000u
#define LOBBYC_RETRY_MS 15000u
/* the lobby said no (id taken, old game): do not hammer it */
#define LOBBYC_RETRY_REJECTED_MS 300000u
#define ACCOUNTS_KEY "lobby_accounts"

/* main thread -> network thread */
enum lobby_cmd_type {
	CMD_LINK_START,
	CMD_UNLINK,     /* arg = account id */
	CMD_ACTIVATE,   /* ids */
	CMD_HOST_START, /* arg = host player, world, players */
	CMD_HOST_STOP,
	CMD_JOIN,       /* ids/count = players of the slots, arg2 = host player */
	CMD_PLAYER_CREATE,   /* account, arg = player id, name */
	CMD_PLAYER_RENAME,   /* arg = player id, name */
	CMD_PLAYER_DECOUPLE, /* arg = player id */
	CMD_PLAYER_DELETE,   /* arg = player id */
	CMD_DELETED_QUERY,   /* query/query_count */
};

struct lobby_cmd {
	enum lobby_cmd_type type;
	char arg[LOBBY_ID_LEN + 1];
	char arg2[48];
	uint16_t players;
	int count;
	char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1];
	char account[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
	int query_count;
	char query[LOBBY_MAX_QUERY][LOBBY_ID_LEN + 1];
};

/* network thread -> main thread */
enum lobby_event_type {
	EV_ONLINE,
	EV_FAILED, /* text = reason, rejected = do not retry soon */
	EV_ACCOUNTS,
	EV_FRIENDS, /* id = for which player */
	EV_LINK_CODE,
	EV_NOTICE,
	EV_JOIN_SESSION, /* session, text = host name */
	EV_JOIN_FAIL,    /* text = reason */
	EV_PLAYER_RESULT, /* request, result, id */
	EV_DELETED,       /* deleted/deleted_count */
};

struct lobby_event {
	enum lobby_event_type type;
	bool rejected;
	uint32_t session;
	uint16_t seconds;
	char id[LOBBY_ID_LEN + 1];
	char text[96];
	uint8_t request, result;         /* EV_PLAYER_RESULT */
	/* big payloads, allocated only for the events that carry them */
	struct lobby_list* list;         /* EV_FRIENDS */
	struct lobby_accounts* accounts; /* EV_ACCOUNTS */
	struct lobby_deleted* deleted;   /* EV_DELETED, LOBBY_MAX_QUERY */
	int deleted_count;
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

/* main thread state */
static enum lobby_client_state state = LOBBYC_OFF;
static char status[96] = "Offline";
static struct lobby_accounts accounts;
static bool accounts_loaded = false;
/* friends per active player */
static struct {
	char player[LOBBY_ID_LEN + 1];
	struct lobby_list list;
} friends_of[LOBBY_MAX_ACTIVE];
static struct lobby_list friends_all;
static struct lobby_list empty_list;
static uint32_t friends_all_version = (uint32_t)-1;
static uint32_t version = 0;
static char notice[96];
static char link_code[LOBBY_CODE_LEN + 1];
static uint32_t link_code_until_ms;
static ptime_t t0;
static bool t0_set = false;
static uint32_t next_try_ms = 0;
static char active_server[64];
/* what the lobby currently knows */
static int sent_active_count = -1;
static char sent_active[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1];
static bool host_announced = false;
static char host_announced_player[LOBBY_ID_LEN + 1];
static char host_announced_world[48];
/* answers to account player actions, oldest first */
#define PLAYER_RESULTS 8
static struct {
	uint8_t request, result;
	char id[LOBBY_ID_LEN + 1];
} player_results[PLAYER_RESULTS];
static int player_result_count;
/* tombstone query: 0 = none, 1 = waiting, 2 = answered, -1 = failed */
static int deleted_state;
static struct lobby_deleted deleted_found[LOBBY_MAX_QUERY];
static int deleted_found_count;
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

static void event_free(struct lobby_event* e) {
	if(!e)
		return;
	free(e->list);
	free(e->accounts);
	free(e->deleted);
	free(e);
}

static struct lobby_event* new_event(enum lobby_event_type type) {
	struct lobby_event* e = calloc(1, sizeof(*e));
	if(!e)
		return NULL;
	e->type = type;
	if(type == EV_FRIENDS)
		e->list = malloc(sizeof(*e->list));
	if(type == EV_ACCOUNTS)
		e->accounts = malloc(sizeof(*e->accounts));
	if(type == EV_DELETED)
		e->deleted = malloc(sizeof(*e->deleted) * LOBBY_MAX_QUERY);
	if((type == EV_FRIENDS && !e->list)
	   || (type == EV_ACCOUNTS && !e->accounts)
	   || (type == EV_DELETED && !e->deleted)) {
		event_free(e);
		return NULL;
	}
	return e;
}

static void post(struct lobby_event* e) {
	/* never block the network thread on a slow game */
	if(e && !tchannel_send(&ev_q, e, false))
		event_free(e);
}

static void post_text(enum lobby_event_type type, const char* text,
					  bool rejected) {
	struct lobby_event* e = new_event(type);
	if(!e)
		return;
	e->rejected = rejected;
	snprintf(e->text, sizeof(e->text), "%s", text ? text : "");
	post(e);
}

static void send_cmd_frame(struct net_conn* c, const struct lobby_cmd* cmd) {
	size_t f;
	switch(cmd->type) {
		case CMD_LINK_START:
			f = net_conn_begin(c, (enum proto_msg)LMSG_LINK_START);
			break;
		case CMD_UNLINK:
			f = net_conn_begin(c, (enum proto_msg)LMSG_UNLINK);
			lobby_write_id(&c->out, cmd->arg);
			break;
		case CMD_ACTIVATE:
			f = net_conn_begin(c, (enum proto_msg)LMSG_ACTIVATE);
			lobby_write_activate(&c->out, cmd->count,
								 (const char(*)[LOBBY_ID_LEN + 1])cmd->ids);
			break;
		case CMD_HOST_START:
			f = net_conn_begin(c, (enum proto_msg)LMSG_HOST_START);
			lobby_write_host_start(&c->out, cmd->arg, cmd->arg2, cmd->players,
								   PROTO_VERSION);
			break;
		case CMD_HOST_STOP:
			f = net_conn_begin(c, (enum proto_msg)LMSG_HOST_STOP);
			break;
		case CMD_JOIN:
			f = net_conn_begin(c, (enum proto_msg)LMSG_JOIN);
			lobby_write_join(&c->out, cmd->count,
							 (const char(*)[LOBBY_ID_LEN + 1])cmd->ids,
							 cmd->arg2);
			break;
		case CMD_PLAYER_CREATE:
			f = net_conn_begin(c, (enum proto_msg)LMSG_PLAYER_CREATE);
			lobby_write_player_create(&c->out, cmd->account, cmd->arg,
									  cmd->name);
			break;
		case CMD_PLAYER_RENAME:
			f = net_conn_begin(c, (enum proto_msg)LMSG_PLAYER_RENAME);
			lobby_write_player_rename(&c->out, cmd->arg, cmd->name);
			break;
		case CMD_PLAYER_DECOUPLE:
		case CMD_PLAYER_DELETE:
			f = net_conn_begin(c, (enum proto_msg)(cmd->type == CMD_PLAYER_DELETE
														? LMSG_PLAYER_DELETE
														: LMSG_PLAYER_DECOUPLE));
			lobby_write_id(&c->out, cmd->arg);
			break;
		case CMD_DELETED_QUERY:
			f = net_conn_begin(c, (enum proto_msg)LMSG_DELETED_QUERY);
			lobby_write_ids(&c->out, cmd->query_count,
							(const char(*)[LOBBY_ID_LEN + 1])cmd->query);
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
	struct net_tls* tls = net_tls_client(fd, t_host);
	if(!tls) {
		printf("[lobby] relay for %s failed: %s\n", friend_name,
			   net_tls_last_error());
		nsock_close(fd);
		return;
	}
	struct wire_buf b;
	wire_init(&b);
	size_t f = proto_frame_begin(&b, (enum proto_msg)LMSG_RELAY_ATTACH);
	lobby_write_attach(&b, session, LOBBY_ROLE_HOST, t_id, t_secret);
	proto_frame_end(&b, f);
	char peer[32];
	snprintf(peer, sizeof(peer), "relay:%.24s", friend_name);
	if(b.oom) {
		net_tls_free(tls);
		nsock_close(fd);
	} else {
		net_host_adopt(fd, tls, peer, b.data, b.len);
	}
	wire_free(&b);
}

/* false if the connection must be closed; reason/rejected set then */
static bool handle_frames(struct net_conn* c, bool* online, char* reason,
						  size_t reason_size, bool* rejected) {
	uint8_t type;
	struct wire_reader r;
	int res;
	while((res = net_conn_peek(c, &type, &r)) == 1) {
		switch(type) {
			case LMSG_LOGIN_OK:
				*online = true;
				post(new_event(EV_ONLINE));
				break;
			case LMSG_LOGIN_FAIL:
				lobby_read_text(&r, reason, reason_size);
				*rejected = true;
				net_conn_pop(c);
				return false;
			case LMSG_ACCOUNTS: {
				struct lobby_event* e = new_event(EV_ACCOUNTS);
				if(e && lobby_read_accounts(&r, e->accounts))
					post(e);
				else
					event_free(e);
			} break;
			case LMSG_FRIENDS: {
				struct lobby_event* e = new_event(EV_FRIENDS);
				if(e && lobby_read_friends(&r, e->id, e->list))
					post(e);
				else
					event_free(e);
			} break;
			case LMSG_LINK_CODE: {
				struct lobby_event* e = new_event(EV_LINK_CODE);
				if(e && lobby_read_link_code(&r, e->text, sizeof(e->text),
											 &e->seconds))
					post(e);
				else
					event_free(e);
			} break;
			case LMSG_NOTICE: {
				char text[96];
				if(lobby_read_text(&r, text, sizeof(text)))
					post_text(EV_NOTICE, text, false);
			} break;
			case LMSG_JOIN_SESSION: {
				struct lobby_event* e = new_event(EV_JOIN_SESSION);
				if(e && lobby_read_session(&r, &e->session, e->text,
										   sizeof(e->text)))
					post(e);
				else
					event_free(e);
			} break;
			case LMSG_JOIN_FAIL: {
				char text[96];
				if(lobby_read_text(&r, text, sizeof(text)))
					post_text(EV_JOIN_FAIL, text, false);
			} break;
			case LMSG_PLAYER_RESULT: {
				struct lobby_event* e = new_event(EV_PLAYER_RESULT);
				if(e && lobby_read_player_result(&r, &e->request, e->id,
												 &e->result))
					post(e);
				else
					event_free(e);
			} break;
			case LMSG_DELETED_RESULT: {
				struct lobby_event* e = new_event(EV_DELETED);
				if(e && lobby_read_deleted(&r, &e->deleted_count, e->deleted,
										   LOBBY_MAX_QUERY))
					post(e);
				else
					event_free(e);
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
	/* certificate dates are checked against the internet time; without it
	 * TLS falls back to the device clock */
	if(!net_time_sync())
		printf("[lobby] no internet time\n");
	int fd = nsock_connect(t_host, t_port);
	thread_connecting = false;
	if(fd < 0) {
		char msg[96];
		snprintf(msg, sizeof(msg), "Lobby unreachable: %s", nsock_last_error());
		post_text(EV_FAILED, msg, false);
		thread_done = true;
		return NULL;
	}

	struct net_conn c;
	net_conn_init(&c, fd, T_NOW());
	c.tls = net_tls_client(fd, t_host);
	if(!c.tls) {
		post_text(EV_FAILED, net_tls_last_error(), false);
		net_conn_close(&c);
		thread_done = true;
		return NULL;
	}
	size_t f = net_conn_begin(&c, (enum proto_msg)LMSG_LOGIN);
	lobby_write_login(&c.out, t_id, t_secret);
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
		bool ww[1] = {net_conn_wait_write(&c)};
		nsock_wait(fds, ww, 1, 20);
	}
	if(!reason[0] && net_conn_tls_error(&c)[0])
		snprintf(reason, sizeof(reason), "%s", net_conn_tls_error(&c));
	net_conn_close(&c);

	if(thread_run) {
		if(!reason[0])
			snprintf(reason, sizeof(reason), "Lost the lobby connection");
		post_text(EV_FAILED, reason, rejected);
	}
	thread_done = true;
	return NULL;
#undef T_NOW
}

/* ---------------------------------------------------- accounts cache */

/* the linked accounts are kept in the config, so the player selection works
 * before the network (or the lobby) is up */
static void accounts_store(void) {
	if(!gstate.config_user.root || !gstate.config_user.filename[0])
		return;
	JSON_Value* arr = json_value_init_array();
	for(int i = 0; i < accounts.count; i++) {
		const struct lobby_account* a = accounts.entries + i;
		JSON_Value* av = json_value_init_object();
		json_object_set_string(json_object(av), "id", a->id);
		json_object_set_string(json_object(av), "name", a->name);
		JSON_Value* pv = json_value_init_array();
		for(int k = 0; k < a->player_count; k++) {
			JSON_Value* p = json_value_init_object();
			json_object_set_string(json_object(p), "id", a->players[k].id);
			json_object_set_string(json_object(p), "name", a->players[k].name);
			json_array_append_value(json_array(pv), p);
		}
		json_object_set_value(json_object(av), "players", pv);
		json_array_append_value(json_array(arr), av);
	}
	json_object_set_value(json_object(gstate.config_user.root), ACCOUNTS_KEY,
						  arr);
	json_serialize_to_file_pretty(gstate.config_user.root,
								  gstate.config_user.filename);
}

static void accounts_load(void) {
	accounts_loaded = true;
	memset(&accounts, 0, sizeof(accounts));
	if(!gstate.config_user.root)
		return;
	JSON_Array* arr = json_object_get_array(
		json_object(gstate.config_user.root), ACCOUNTS_KEY);
	for(size_t i = 0;
		arr && i < json_array_get_count(arr) && accounts.count < LOBBY_MAX_ACCOUNTS;
		i++) {
		JSON_Object* ao = json_array_get_object(arr, i);
		const char* id = ao ? json_object_get_string(ao, "id") : NULL;
		const char* name = ao ? json_object_get_string(ao, "name") : NULL;
		if(!id || !name)
			continue;
		struct lobby_account* a = &accounts.entries[accounts.count++];
		snprintf(a->id, sizeof(a->id), "%s", id);
		snprintf(a->name, sizeof(a->name), "%s", name);
		JSON_Array* pa = json_object_get_array(ao, "players");
		for(size_t k = 0; pa && k < json_array_get_count(pa)
			&& a->player_count < LOBBY_MAX_PLAYERS;
			k++) {
			JSON_Object* po = json_array_get_object(pa, k);
			const char* pid = po ? json_object_get_string(po, "id") : NULL;
			const char* pname = po ? json_object_get_string(po, "name") : NULL;
			if(!pid || !pname)
				continue;
			struct lobby_profile* pr = &a->players[a->player_count++];
			snprintf(pr->id, sizeof(pr->id), "%s", pid);
			snprintf(pr->name, sizeof(pr->name), "%s", pname);
		}
	}
	version++;
}

/* ---------------------------------------------------- main thread */

static void drain_cmds(void) {
	void* p;
	while(tchannel_receive(&cmd_q, &p, false))
		free(p);
}

/* hand a command to the network thread; false (and freed) when offline */
static bool queue(struct lobby_cmd* c) {
	if(!c)
		return false;
	if(state != LOBBYC_ONLINE || !queues_ready
	   || !tchannel_send(&cmd_q, c, false)) {
		free(c);
		return false;
	}
	return true;
}

static struct lobby_cmd* new_cmd(enum lobby_cmd_type type) {
	struct lobby_cmd* c = calloc(1, sizeof(*c));
	if(c)
		c->type = type;
	return c;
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

static void reset_friends(void) {
	memset(friends_of, 0, sizeof(friends_of));
	version++;
}

/* the lobby forgot everything about us (new connection) */
static void reset_sent(void) {
	sent_active_count = -1;
	host_announced = false;
}

static void start_thread(void) {
	snprintf(t_id, sizeof(t_id), "%s", identity_console_id());
	snprintf(t_secret, sizeof(t_secret), "%s", identity_secret());

	if(!queues_ready) {
		tchannel_init(&cmd_q, LOBBYC_QUEUE);
		tchannel_init(&ev_q, LOBBYC_QUEUE);
		queues_ready = true;
	}
	drain_cmds();
	reset_sent();
	state = LOBBYC_CONNECTING;
	snprintf(status, sizeof(status), "Connecting to the lobby ...");
	thread_done = false;
	thread_run = true;
	thread_started = true;
	/* TLS handshakes need well over the Wii's default 8 KB of stack */
	thread_create_stack(&net_thread, lobby_thread_main, NULL, 10, NET_THREAD_STACK);
}

/* only call once thread_done is set (or to wait for it) */
static void join_thread(void) {
	if(!thread_started)
		return;
	thread_run = false;
	thread_join(&net_thread);
	thread_started = false;
}

static void join_finish(int result, const char* text, uint32_t session) {
	if(!join_waiting)
		return;
	join_waiting = false;
	join_result = result;
	join_session = session;
	snprintf(join_text, sizeof(join_text), "%s", text);
}

static void handle_event(struct lobby_event* e) {
	switch(e->type) {
		case EV_ONLINE:
			state = LOBBYC_ONLINE;
			reset_sent();
			snprintf(status, sizeof(status), "Online");
			break;
		case EV_FAILED:
			state = LOBBYC_FAILED;
			snprintf(status, sizeof(status), "%s", e->text);
			next_try_ms = now_ms()
				+ (e->rejected ? LOBBYC_RETRY_REJECTED_MS : LOBBYC_RETRY_MS);
			reset_friends();
			reset_sent();
			link_code[0] = 0;
			join_finish(-1, e->text, 0);
			if(deleted_state == 1)
				deleted_state = -1;
			break;
		case EV_ACCOUNTS: {
			/* the list comes on every connect: write the config (SD card on
			 * the Wii) only when it really changed */
			bool changed = memcmp(&accounts, e->accounts, sizeof(accounts)) != 0;
			accounts = *e->accounts;
			accounts_loaded = true;
			if(changed)
				accounts_store();
			players_accounts_changed(&accounts);
			version++;
		} break;
		case EV_PLAYER_RESULT:
			/* this console decoupled the player: it stays here as a local
			 * one (the answer comes before the new account list) */
			if(e->request == LMSG_PLAYER_DECOUPLE && e->result == LPR_OK)
				players_make_local(e->id);
			if(player_result_count == PLAYER_RESULTS) {
				memmove(player_results, player_results + 1,
						sizeof(player_results[0]) * (PLAYER_RESULTS - 1));
				player_result_count--;
			}
			player_results[player_result_count].request = e->request;
			player_results[player_result_count].result = e->result;
			snprintf(player_results[player_result_count].id, LOBBY_ID_LEN + 1,
					 "%s", e->id);
			player_result_count++;
			version++;
			break;
		case EV_DELETED:
			deleted_found_count = e->deleted_count;
			memcpy(deleted_found, e->deleted,
				   sizeof(deleted_found[0]) * (size_t)e->deleted_count);
			deleted_state = 2;
			break;
		case EV_FRIENDS: {
			int slot = -1;
			for(int i = 0; i < LOBBY_MAX_ACTIVE && slot < 0; i++)
				if(!strcmp(friends_of[i].player, e->id))
					slot = i;
			for(int i = 0; i < LOBBY_MAX_ACTIVE && slot < 0; i++)
				if(!friends_of[i].player[0])
					slot = i;
			if(slot >= 0) {
				snprintf(friends_of[slot].player,
						 sizeof(friends_of[slot].player), "%s", e->id);
				friends_of[slot].list = *e->list;
				version++;
			}
		} break;
		case EV_LINK_CODE:
			snprintf(link_code, sizeof(link_code), "%s", e->text);
			link_code_until_ms = now_ms() + e->seconds * 1000u;
			break;
		case EV_NOTICE:
			snprintf(notice, sizeof(notice), "%s", e->text);
			/* a confirmed link ends the code display */
			if(!strncmp(e->text, "Account ", 8))
				link_code[0] = 0;
			break;
		case EV_JOIN_SESSION: join_finish(1, e->text, e->session); break;
		case EV_JOIN_FAIL: join_finish(-1, e->text, 0); break;
	}
}

/* account players of the local slots: only they are online (local players
 * play in the LAN only) */
static int local_players(char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1]) {
	int n = 0;
	int slots = splitscreen_player_count();
	if(slots > LOBBY_MAX_ACTIVE)
		slots = LOBBY_MAX_ACTIVE;
	for(int s = 0; s < slots; s++) {
		const struct player_entry* pe = players_find(identity_local_profile(s));
		if(!pe || pe->kind != PLAYER_ACCOUNT)
			continue;
		const char* pid = pe->id;
		bool dup = false;
		for(int k = 0; k < n; k++)
			if(!strcmp(ids[k], pid))
				dup = true;
		if(!dup)
			snprintf(ids[n++], LOBBY_ID_LEN + 1, "%s", pid);
	}
	return n;
}

/* keep the lobby in sync: who plays here, what we host */
static void sync_presence(void) {
	char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1];
	int n = local_players(ids);
	bool same = n == sent_active_count;
	for(int i = 0; same && i < n; i++)
		if(strcmp(ids[i], sent_active[i]))
			same = false;
	if(!same) {
		struct lobby_cmd* c = new_cmd(CMD_ACTIVATE);
		if(c) {
			c->count = n;
			memcpy(c->ids, ids, sizeof(ids));
			queue(c);
			sent_active_count = n;
			memcpy(sent_active, ids, sizeof(ids));
			host_announced = false; /* the lobby drops hosting of gone players */
		}
	}

	/* online only account players play: a world is announced to friends
	 * when every slot of this console is one; the host is the first */
	int slots = splitscreen_player_count();
	bool hosting = net_host_running() && net_host_friends() && n > 0
		&& identity_first_local_slot(slots) < 0;
	uint16_t count = (uint16_t)(net_host_remote_players() + 1);
	if(hosting
	   && (!host_announced || count != host_announced_players
		   || strcmp(host_announced_world, net_host_world())
		   || strcmp(host_announced_player, ids[0]))) {
		struct lobby_cmd* c = new_cmd(CMD_HOST_START);
		if(c) {
			snprintf(c->arg, sizeof(c->arg), "%s", ids[0]);
			snprintf(c->arg2, sizeof(c->arg2), "%s", net_host_world());
			c->players = count;
			queue(c);
			host_announced = true;
			host_announced_players = count;
			snprintf(host_announced_player, sizeof(host_announced_player), "%s",
					 ids[0]);
			snprintf(host_announced_world, sizeof(host_announced_world), "%s",
					 net_host_world());
		}
	} else if(!hosting && host_announced) {
		queue(new_cmd(CMD_HOST_STOP));
		host_announced = false;
	}
}

void lobby_client_update(void) {
	uint32_t now = now_ms();
	if(!accounts_loaded)
		accounts_load();

	if(queues_ready) {
		void* p;
		for(int k = 0; k < 16 && tchannel_receive(&ev_q, &p, false); k++) {
			handle_event(p);
			event_free(p);
		}
	}
	if(link_code[0] && (int32_t)(now - link_code_until_ms) > 0)
		link_code[0] = 0;

	const char* server = configured_server();
	bool want = gstate.network && server[0];

	/* server address changed in the settings: reconnect */
	if(thread_started && strcmp(active_server, server)) {
		if(thread_connecting)
			return; /* wait until the connect returns */
		join_thread();
		state = LOBBYC_OFF;
		reset_friends();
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

	if(state == LOBBYC_ONLINE)
		sync_presence();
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

const struct lobby_accounts* lobby_client_accounts(void) {
	if(!accounts_loaded)
		accounts_load();
	return &accounts;
}

const struct lobby_list* lobby_client_friends_of(int slot) {
	const char* pid = identity_local_profile(slot);
	if(!pid || state != LOBBYC_ONLINE)
		return &empty_list;
	for(int i = 0; i < LOBBY_MAX_ACTIVE; i++)
		if(!strcmp(friends_of[i].player, pid))
			return &friends_of[i].list;
	return &empty_list;
}

const struct lobby_list* lobby_client_friends(void) {
	if(friends_all_version == version)
		return &friends_all;
	friends_all_version = version;
	friends_all.count = 0;
	char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1];
	int n = state == LOBBYC_ONLINE ? local_players(ids) : 0;
	for(int a = 0; a < n; a++) {
		for(int i = 0; i < LOBBY_MAX_ACTIVE; i++) {
			if(strcmp(friends_of[i].player, ids[a]))
				continue;
			const struct lobby_list* l = &friends_of[i].list;
			for(int k = 0; k < l->count && friends_all.count < LOBBY_MAX_LIST;
				k++) {
				/* local players are not friends of themselves */
				bool skip = false;
				for(int m = 0; m < n; m++)
					if(!strcmp(l->entries[k].id, ids[m]))
						skip = true;
				for(int m = 0; m < friends_all.count; m++)
					if(!strcmp(friends_all.entries[m].id, l->entries[k].id))
						skip = true;
				if(!skip)
					friends_all.entries[friends_all.count++] = l->entries[k];
			}
		}
	}
	return &friends_all;
}

bool lobby_client_has_player(void) {
	char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1];
	return local_players(ids) > 0;
}

bool lobby_client_take_notice(char* out, size_t size) {
	if(!notice[0])
		return false;
	snprintf(out, size, "%s", notice);
	notice[0] = 0;
	return true;
}

void lobby_client_link_start(void) {
	link_code[0] = 0;
	queue(new_cmd(CMD_LINK_START));
}

void lobby_client_link_cancel(void) {
	link_code[0] = 0;
}

const char* lobby_client_link_code(int* seconds_left) {
	if(seconds_left)
		*seconds_left = link_code[0]
			? (int)((int32_t)(link_code_until_ms - now_ms()) / 1000)
			: 0;
	return link_code;
}

void lobby_client_unlink(const char* account_id) {
	struct lobby_cmd* c = new_cmd(CMD_UNLINK);
	if(c) {
		snprintf(c->arg, sizeof(c->arg), "%s", account_id);
		queue(c);
	}
}

bool lobby_client_join(const char* host_player_id) {
	join_result = 0;
	join_waiting = false;
	char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1];
	if(state != LOBBYC_ONLINE) {
		join_result = -1;
		snprintf(join_text, sizeof(join_text), "Not connected to the lobby");
		return false;
	}
	int n = local_players(ids);
	int local = identity_first_local_slot(splitscreen_player_count());
	if(n == 0 || local >= 0) {
		char name[LOBBY_NAME_LEN + 1];
		identity_local_name(local >= 0 ? local : 0, name, sizeof(name));
		join_result = -1;
		snprintf(join_text, sizeof(join_text),
				 "%s is a local player - sync them to an account to play "
				 "online",
				 name);
		return false;
	}
	struct lobby_cmd* c = new_cmd(CMD_JOIN);
	if(!c)
		return false;
	c->count = n;
	memcpy(c->ids, ids, sizeof(ids));
	snprintf(c->arg2, sizeof(c->arg2), "%s", host_player_id);
	join_waiting = true;
	queue(c);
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

/* -------------------------------------------- account player actions */

static bool player_cmd(enum lobby_cmd_type type, const char* account,
					   const char* id, const char* name) {
	struct lobby_cmd* c = new_cmd(type);
	if(!c)
		return false;
	snprintf(c->account, sizeof(c->account), "%s", account ? account : "");
	snprintf(c->arg, sizeof(c->arg), "%s", id);
	snprintf(c->name, sizeof(c->name), "%s", name ? name : "");
	return queue(c);
}

bool lobby_client_player_create(const char* account_id, const char* id,
								const char* name) {
	return player_cmd(CMD_PLAYER_CREATE, account_id, id, name);
}

bool lobby_client_player_rename(const char* id, const char* name) {
	return player_cmd(CMD_PLAYER_RENAME, NULL, id, name);
}

bool lobby_client_player_decouple(const char* id) {
	return player_cmd(CMD_PLAYER_DECOUPLE, NULL, id, NULL);
}

bool lobby_client_player_delete(const char* id) {
	return player_cmd(CMD_PLAYER_DELETE, NULL, id, NULL);
}

int lobby_client_player_poll(uint8_t* request, char id[LOBBY_ID_LEN + 1],
							 uint8_t* result) {
	if(player_result_count == 0)
		return 0;
	*request = player_results[0].request;
	*result = player_results[0].result;
	snprintf(id, LOBBY_ID_LEN + 1, "%s", player_results[0].id);
	memmove(player_results, player_results + 1,
			sizeof(player_results[0]) * (size_t)(player_result_count - 1));
	player_result_count--;
	return 1;
}

bool lobby_client_deleted_query(int count,
								const char ids[][LOBBY_ID_LEN + 1]) {
	deleted_found_count = 0;
	struct lobby_cmd* c = new_cmd(CMD_DELETED_QUERY);
	if(!c) {
		deleted_state = -1;
		return false;
	}
	c->query_count = count < LOBBY_MAX_QUERY ? count : LOBBY_MAX_QUERY;
	memcpy(c->query, ids, sizeof(c->query[0]) * (size_t)c->query_count);
	deleted_state = queue(c) ? 1 : -1;
	return deleted_state == 1;
}

int lobby_client_deleted_poll(int* count, struct lobby_deleted* out, int max) {
	if(deleted_state == 1)
		return 0;
	if(deleted_state != 2)
		return -1;
	int n = deleted_found_count < max ? deleted_found_count : max;
	memcpy(out, deleted_found, sizeof(out[0]) * (size_t)n);
	*count = n;
	return 1;
}
