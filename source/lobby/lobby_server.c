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
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../network/lobby_proto.h"
#include "../network/net_conn.h"
#include "../network/net_socket.h"
#include "../network/protocol.h"
#include "../parson/parson.h"
#include "lobby_server.h"
#include "sha256.h"

#define LOGIN_TIMEOUT_MS 10000u   /* first frame must arrive by then */
#define SESSION_TIMEOUT_MS 20000u /* both relay ends must attach by then */
#define RELAY_MAX_PENDING (1024u * 1024u)
#define SEARCH_MAX_RESULTS 20

/* ------------------------------------------------------------ data model */

struct account {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
	char secret_hash[65];
};

struct pair {
	int a, b; /* account indices; friendship a<->b, request a->b */
};

enum conn_kind {
	CONN_NEW,        /* waiting for LOGIN or RELAY_ATTACH */
	CONN_CONTROL,    /* logged in */
	CONN_RELAY_WAIT, /* attached, waiting for the other end */
	CONN_RELAY,      /* raw forwarding to peer */
};

struct lconn {
	struct net_conn c;
	enum conn_kind kind;
	int account;
	char addr[32];
	uint32_t created_ms;
	/* control: hosting for friends */
	bool hosting;
	char world[48];
	uint16_t players;
	uint16_t game_version;
	/* relay */
	uint32_t session;
	struct lconn* peer;
	bool dead;
};

struct session {
	uint32_t id;
	int host_acc;
	int client_acc;
	struct lconn* host;
	struct lconn* client;
	uint32_t created_ms;
};

static struct account* accounts;
static int account_count, account_cap;
static struct pair* friends;
static int friend_count, friend_cap;
static struct pair* requests;
static int request_count, request_cap;
static struct lconn** conns;
static int conn_count, conn_cap;
static struct session* sessions;
static int session_count, session_cap;

static const struct lobby_config* config;
static uint32_t t0_sec;

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)((uint32_t)(ts.tv_sec - t0_sec) * 1000u
					  + (uint32_t)(ts.tv_nsec / 1000000));
}

static void lobby_log(const char* fmt, ...) {
	if(config->quiet)
		return;
	va_list args;
	va_start(args, fmt);
	printf("[lobby] ");
	vprintf(fmt, args);
	printf("\n");
	va_end(args);
	fflush(stdout);
}

/* grow a dynamic array by one element */
static bool grow(void** data, int* count, int* cap, size_t elem) {
	if(*count < *cap)
		return true;
	int ncap = *cap ? *cap * 2 : 16;
	void* n = realloc(*data, elem * (size_t)ncap);
	if(!n)
		return false;
	*data = n;
	*cap = ncap;
	return true;
}

static int find_account(const char* id) {
	for(int i = 0; i < account_count; i++)
		if(!strcmp(accounts[i].id, id))
			return i;
	return -1;
}

static int find_pair(struct pair* list, int count, int a, int b,
					 bool unordered) {
	for(int i = 0; i < count; i++)
		if((list[i].a == a && list[i].b == b)
		   || (unordered && list[i].a == b && list[i].b == a))
			return i;
	return -1;
}

static void remove_pair(struct pair* list, int* count, int index) {
	list[index] = list[--(*count)];
}

static bool valid_hex(const char* s, size_t len) {
	if(strlen(s) != len)
		return false;
	for(size_t i = 0; i < len; i++)
		if(!isxdigit((unsigned char)s[i]))
			return false;
	return true;
}

/* ----------------------------------------------------------- persistence */

static void data_save(void) {
	JSON_Value* root = json_value_init_object();
	JSON_Object* o = json_object(root);

	JSON_Value* av = json_value_init_array();
	for(int i = 0; i < account_count; i++) {
		JSON_Value* e = json_value_init_object();
		json_object_set_string(json_object(e), "id", accounts[i].id);
		json_object_set_string(json_object(e), "name", accounts[i].name);
		json_object_set_string(json_object(e), "secret",
							   accounts[i].secret_hash);
		json_array_append_value(json_array(av), e);
	}
	json_object_set_value(o, "accounts", av);

	struct {
		const char* key;
		struct pair* list;
		int count;
	} lists[2] = {{"friends", friends, friend_count},
				  {"requests", requests, request_count}};
	for(int l = 0; l < 2; l++) {
		JSON_Value* pv = json_value_init_array();
		for(int i = 0; i < lists[l].count; i++) {
			JSON_Value* e = json_value_init_array();
			json_array_append_string(json_array(e),
									 accounts[lists[l].list[i].a].id);
			json_array_append_string(json_array(e),
									 accounts[lists[l].list[i].b].id);
			json_array_append_value(json_array(pv), e);
		}
		json_object_set_value(o, lists[l].key, pv);
	}

	/* write a temporary file and rename it: a crash never leaves a half
	 * written data file */
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.tmp", config->data_file);
	if(json_serialize_to_file_pretty(root, tmp) == JSONSuccess)
		rename(tmp, config->data_file);
	json_value_free(root);
}

static void data_load_pairs(JSON_Object* o, const char* key, struct pair** list,
							int* count, int* cap) {
	JSON_Array* arr = json_object_get_array(o, key);
	for(size_t i = 0; arr && i < json_array_get_count(arr); i++) {
		JSON_Array* p = json_array_get_array(arr, i);
		if(!p || json_array_get_count(p) != 2)
			continue;
		const char* ida = json_array_get_string(p, 0);
		const char* idb = json_array_get_string(p, 1);
		int a = ida ? find_account(ida) : -1;
		int b = idb ? find_account(idb) : -1;
		if(a < 0 || b < 0 || !grow((void**)list, count, cap, sizeof(**list)))
			continue;
		(*list)[(*count)++] = (struct pair) {a, b};
	}
}

static void data_load(void) {
	JSON_Value* root = json_parse_file(config->data_file);
	if(!root) {
		lobby_log("no data file yet (%s), starting empty", config->data_file);
		return;
	}
	JSON_Object* o = json_object(root);
	JSON_Array* arr = json_object_get_array(o, "accounts");
	for(size_t i = 0; arr && i < json_array_get_count(arr); i++) {
		JSON_Object* e = json_array_get_object(arr, i);
		const char* id = e ? json_object_get_string(e, "id") : NULL;
		const char* name = e ? json_object_get_string(e, "name") : NULL;
		const char* secret = e ? json_object_get_string(e, "secret") : NULL;
		if(!id || !name || !secret || !valid_hex(id, LOBBY_ID_LEN)
		   || !grow((void**)&accounts, &account_count, &account_cap,
					sizeof(*accounts)))
			continue;
		struct account* a = accounts + account_count++;
		snprintf(a->id, sizeof(a->id), "%s", id);
		snprintf(a->name, sizeof(a->name), "%s", name);
		snprintf(a->secret_hash, sizeof(a->secret_hash), "%s", secret);
	}
	data_load_pairs(o, "friends", &friends, &friend_count, &friend_cap);
	data_load_pairs(o, "requests", &requests, &request_count, &request_cap);
	json_value_free(root);
	lobby_log("loaded %d accounts, %d friendships, %d requests",
			  account_count, friend_count, request_count);
}

/* ------------------------------------------------------------- messaging */

static struct lconn* control_of(int account) {
	for(int i = 0; i < conn_count; i++)
		if(conns[i]->kind == CONN_CONTROL && conns[i]->account == account
		   && !conns[i]->dead)
			return conns[i];
	return NULL;
}

static void send_text(struct lconn* lc, enum lobby_msg type, const char* text) {
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)type);
	lobby_write_text(&lc->c.out, text);
	net_conn_end(&lc->c, f);
}

static void send_empty(struct lconn* lc, enum lobby_msg type) {
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)type);
	net_conn_end(&lc->c, f);
}

static void fill_player(struct lobby_player* p, int account, bool presence) {
	memset(p, 0, sizeof(*p));
	snprintf(p->id, sizeof(p->id), "%s", accounts[account].id);
	snprintf(p->name, sizeof(p->name), "%s", accounts[account].name);
	if(!presence)
		return;
	struct lconn* lc = control_of(account);
	p->online = lc != NULL;
	if(lc && lc->hosting) {
		p->hosting = true;
		snprintf(p->world, sizeof(p->world), "%s", lc->world);
		p->players = lc->players;
		p->game_version = lc->game_version;
	}
}

static void push_friends(int account) {
	struct lconn* lc = control_of(account);
	if(!lc)
		return;
	static struct lobby_list list;
	list.count = 0;
	for(int i = 0; i < friend_count && list.count < LOBBY_MAX_LIST; i++) {
		int other = friends[i].a == account ? friends[i].b
			: friends[i].b == account	   ? friends[i].a
										   : -1;
		if(other >= 0)
			fill_player(&list.entries[list.count++], other, true);
	}
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_FRIENDS);
	lobby_write_list(&lc->c.out, &list);
	net_conn_end(&lc->c, f);
}

static void push_requests(int account) {
	struct lconn* lc = control_of(account);
	if(!lc)
		return;
	static struct lobby_list list;
	list.count = 0;
	for(int i = 0; i < request_count && list.count < LOBBY_MAX_LIST; i++)
		if(requests[i].b == account)
			fill_player(&list.entries[list.count++], requests[i].a, false);
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_REQUESTS);
	lobby_write_list(&lc->c.out, &list);
	net_conn_end(&lc->c, f);
}

/* presence or hosting of account changed: refresh its friends' lists */
static void notify_friends(int account) {
	for(int i = 0; i < friend_count; i++) {
		if(friends[i].a == account)
			push_friends(friends[i].b);
		else if(friends[i].b == account)
			push_friends(friends[i].a);
	}
}

/* ------------------------------------------------------------- sessions */

static struct session* find_session(uint32_t id) {
	for(int i = 0; i < session_count; i++)
		if(sessions[i].id == id)
			return sessions + i;
	return NULL;
}

static void remove_session(struct session* s) {
	*s = sessions[--session_count];
}

static uint32_t new_session_id(void) {
	uint32_t id;
	do {
		id = ((uint32_t)rand() << 16) ^ (uint32_t)rand() ^ now_ms();
	} while(id == 0 || find_session(id));
	return id;
}

/* -------------------------------------------------------------- handlers */

static void handle_login(struct lconn* lc, struct wire_reader* r) {
	uint16_t version;
	char id[LOBBY_ID_LEN + 1], secret[40], name[LOBBY_NAME_LEN + 1];
	if(!lobby_read_login(r, &version, id, secret, name)
	   || !valid_hex(id, LOBBY_ID_LEN) || !valid_hex(secret, 32)) {
		send_text(lc, LMSG_LOGIN_FAIL, "Invalid login");
		lc->dead = true;
		return;
	}
	if(version != LOBBY_PROTO_VERSION) {
		send_text(lc, LMSG_LOGIN_FAIL, "Please update the game");
		lc->dead = true;
		return;
	}

	char hash[65];
	sha256_hex(secret, strlen(secret), hash);
	int acc = find_account(id);
	if(acc >= 0) {
		if(strcmp(accounts[acc].secret_hash, hash)) {
			send_text(lc, LMSG_LOGIN_FAIL,
					  "This console id belongs to another console");
			lc->dead = true;
			lobby_log("%s: wrong secret for %s", lc->addr, id);
			return;
		}
	} else {
		if(!grow((void**)&accounts, &account_count, &account_cap,
				 sizeof(*accounts))) {
			lc->dead = true;
			return;
		}
		acc = account_count++;
		snprintf(accounts[acc].id, sizeof(accounts[acc].id), "%s", id);
		snprintf(accounts[acc].secret_hash, sizeof(accounts[acc].secret_hash),
				 "%s", hash);
		accounts[acc].name[0] = 0;
		lobby_log("new account %s", id);
	}
	if(name[0] && strcmp(accounts[acc].name, name)) {
		snprintf(accounts[acc].name, sizeof(accounts[acc].name), "%s", name);
		data_save();
	} else if(acc == account_count - 1) {
		data_save();
	}

	/* one control connection per console: the newest wins */
	struct lconn* old = control_of(acc);
	if(old)
		old->dead = true;

	lc->kind = CONN_CONTROL;
	lc->account = acc;
	send_empty(lc, LMSG_LOGIN_OK);
	lobby_log("%s logged in as '%s' (%s)", lc->addr, accounts[acc].name, id);
	push_friends(acc);
	push_requests(acc);
	notify_friends(acc);
}

static void handle_search(struct lconn* lc, struct wire_reader* r) {
	char query[LOBBY_NAME_LEN + 1];
	if(!lobby_read_text(r, query, sizeof(query)))
		return;
	for(char* c = query; *c; c++)
		*c = (char)tolower((unsigned char)*c);

	static struct lobby_list list;
	list.count = 0;
	for(int i = 0; i < account_count && list.count < SEARCH_MAX_RESULTS; i++) {
		if(i == lc->account || !accounts[i].name[0])
			continue;
		char lower[LOBBY_NAME_LEN + 1];
		snprintf(lower, sizeof(lower), "%s", accounts[i].name);
		for(char* c = lower; *c; c++)
			*c = (char)tolower((unsigned char)*c);
		if(!query[0] || strstr(lower, query))
			/* presence stays hidden from strangers */
			fill_player(&list.entries[list.count++], i, false);
	}
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_SEARCH_RESULT);
	lobby_write_list(&lc->c.out, &list);
	net_conn_end(&lc->c, f);
}

static void handle_friend_request(struct lconn* lc, struct wire_reader* r) {
	char id[LOBBY_ID_LEN + 1];
	if(!lobby_read_id(r, id))
		return;
	int me = lc->account, other = find_account(id);
	if(other < 0 || other == me) {
		send_text(lc, LMSG_NOTICE, "Player not found");
		return;
	}
	if(find_pair(friends, friend_count, me, other, true) >= 0) {
		send_text(lc, LMSG_NOTICE, "You are already friends");
		return;
	}
	/* they already asked us: that is a yes from both sides */
	int reverse = find_pair(requests, request_count, other, me, false);
	if(reverse >= 0) {
		remove_pair(requests, &request_count, reverse);
		if(grow((void**)&friends, &friend_count, &friend_cap,
				sizeof(*friends)))
			friends[friend_count++] = (struct pair) {me, other};
		data_save();
		push_friends(me);
		push_friends(other);
		push_requests(me);
		send_text(lc, LMSG_NOTICE, "You are now friends");
		return;
	}
	if(find_pair(requests, request_count, me, other, false) < 0) {
		if(!grow((void**)&requests, &request_count, &request_cap,
				 sizeof(*requests)))
			return;
		requests[request_count++] = (struct pair) {me, other};
		data_save();
	}
	push_requests(other);
	send_text(lc, LMSG_NOTICE, "Friend request sent");
	struct lconn* target = control_of(other);
	if(target) {
		char msg[64];
		snprintf(msg, sizeof(msg), "Friend request from %s",
				 accounts[me].name);
		send_text(target, LMSG_NOTICE, msg);
	}
}

static void handle_friend_respond(struct lconn* lc, struct wire_reader* r) {
	char id[LOBBY_ID_LEN + 1];
	bool accept;
	if(!lobby_read_respond(r, id, &accept))
		return;
	int me = lc->account, other = find_account(id);
	int req = other >= 0 ? find_pair(requests, request_count, other, me, false)
						 : -1;
	if(req < 0)
		return;
	remove_pair(requests, &request_count, req);
	if(accept && find_pair(friends, friend_count, me, other, true) < 0
	   && grow((void**)&friends, &friend_count, &friend_cap,
			   sizeof(*friends)))
		friends[friend_count++] = (struct pair) {other, me};
	data_save();
	push_requests(me);
	if(accept) {
		push_friends(me);
		push_friends(other);
		struct lconn* oc = control_of(other);
		if(oc) {
			char msg[64];
			snprintf(msg, sizeof(msg), "%s accepted your request",
					 accounts[me].name);
			send_text(oc, LMSG_NOTICE, msg);
		}
	}
}

static void handle_friend_remove(struct lconn* lc, struct wire_reader* r) {
	char id[LOBBY_ID_LEN + 1];
	if(!lobby_read_id(r, id))
		return;
	int other = find_account(id);
	int fr = other >= 0
		? find_pair(friends, friend_count, lc->account, other, true)
		: -1;
	if(fr < 0)
		return;
	remove_pair(friends, &friend_count, fr);
	data_save();
	push_friends(lc->account);
	push_friends(other);
}

static void handle_join(struct lconn* lc, struct wire_reader* r) {
	char id[LOBBY_ID_LEN + 1];
	if(!lobby_read_id(r, id))
		return;
	int host = find_account(id);
	struct lconn* hc = host >= 0 ? control_of(host) : NULL;
	if(host < 0 || find_pair(friends, friend_count, lc->account, host, true) < 0) {
		send_text(lc, LMSG_JOIN_FAIL, "Not a friend");
		return;
	}
	if(!hc || !hc->hosting) {
		send_text(lc, LMSG_JOIN_FAIL, "The world is not open any more");
		return;
	}
	if(!grow((void**)&sessions, &session_count, &session_cap,
			 sizeof(*sessions)))
		return;
	struct session* s = sessions + session_count++;
	s->id = new_session_id();
	s->host_acc = host;
	s->client_acc = lc->account;
	s->host = s->client = NULL;
	s->created_ms = now_ms();

	size_t f = net_conn_begin(&hc->c, (enum proto_msg)LMSG_RELAY_OPEN);
	lobby_write_session(&hc->c.out, s->id, accounts[lc->account].name);
	net_conn_end(&hc->c, f);
	f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_JOIN_SESSION);
	lobby_write_session(&lc->c.out, s->id, accounts[host].name);
	net_conn_end(&lc->c, f);
	lobby_log("relay session %08x: %s -> %s", s->id,
			  accounts[lc->account].name, accounts[host].name);
}

static void handle_attach(struct lconn* lc, struct wire_reader* r) {
	uint32_t sid;
	enum lobby_role role;
	char id[LOBBY_ID_LEN + 1], secret[40];
	struct session* s = NULL;
	int acc = -1;
	if(lobby_read_attach(r, &sid, &role, id, secret)) {
		s = find_session(sid);
		acc = find_account(id);
	}
	char hash[65];
	sha256_hex(secret, strlen(secret), hash);
	bool ok = s && acc >= 0 && !strcmp(accounts[acc].secret_hash, hash)
		&& ((role == LOBBY_ROLE_HOST && acc == s->host_acc && !s->host)
			|| (role == LOBBY_ROLE_CLIENT && acc == s->client_acc
				&& !s->client));
	if(!ok) {
		lc->dead = true;
		return;
	}

	lc->kind = CONN_RELAY_WAIT;
	lc->account = acc;
	lc->session = sid;
	lc->c.keepalive = false; /* the stream belongs to the game endpoints */
	if(role == LOBBY_ROLE_HOST)
		s->host = lc;
	else
		s->client = lc;

	if(s->host && s->client) {
		s->host->peer = s->client;
		s->client->peer = s->host;
		s->host->kind = s->client->kind = CONN_RELAY;
		lobby_log("relay session %08x connected", sid);
		remove_session(s);
	}
}

/* returns false if the connection must be dropped */
static bool handle_frames(struct lconn* lc) {
	uint8_t type;
	struct wire_reader r;
	int res;
	while(!lc->dead && lc->kind != CONN_RELAY && lc->kind != CONN_RELAY_WAIT
		  && (res = net_conn_peek(&lc->c, &type, &r)) == 1) {
		if(lc->kind == CONN_NEW) {
			if(type == LMSG_LOGIN)
				handle_login(lc, &r);
			else if(type == LMSG_RELAY_ATTACH)
				handle_attach(lc, &r);
			else
				lc->dead = true;
		} else if(type == PMSG_PING) {
			uint32_t t = wire_get_u32(&r);
			size_t f = net_conn_begin(&lc->c, PMSG_PONG);
			wire_u32(&lc->c.out, t);
			net_conn_end(&lc->c, f);
		} else {
			switch(type) {
				case LMSG_SET_NAME: {
					char name[LOBBY_NAME_LEN + 1];
					if(lobby_read_text(&r, name, sizeof(name)) && name[0]) {
						snprintf(accounts[lc->account].name,
								 sizeof(accounts[lc->account].name), "%s",
								 name);
						data_save();
						notify_friends(lc->account);
					}
				} break;
				case LMSG_SEARCH: handle_search(lc, &r); break;
				case LMSG_FRIEND_REQUEST: handle_friend_request(lc, &r); break;
				case LMSG_FRIEND_RESPOND: handle_friend_respond(lc, &r); break;
				case LMSG_FRIEND_REMOVE: handle_friend_remove(lc, &r); break;
				case LMSG_HOST_START:
					if(lobby_read_host_start(&r, lc->world, sizeof(lc->world),
											 &lc->players,
											 &lc->game_version)) {
						bool changed = !lc->hosting;
						lc->hosting = true;
						if(changed)
							lobby_log("'%s' hosts '%s'",
									  accounts[lc->account].name, lc->world);
						notify_friends(lc->account);
					}
					break;
				case LMSG_HOST_STOP:
					if(lc->hosting) {
						lc->hosting = false;
						notify_friends(lc->account);
					}
					break;
				case LMSG_JOIN: handle_join(lc, &r); break;
				default: break;
			}
		}
		net_conn_pop(&lc->c);
	}
	return !lc->dead && !lc->c.closed;
}

/* raw forwarding between the two ends of a relay */
static void forward(struct lconn* lc) {
	if(!lc->peer || lc->peer->dead)
		return;
	size_t avail = lc->c.in.len - lc->c.in_pos;
	if(avail == 0 || net_conn_pending(&lc->peer->c) > RELAY_MAX_PENDING)
		return;
	wire_bytes(&lc->peer->c.out, lc->c.in.data + lc->c.in_pos, avail);
	lc->c.in_pos += avail;
}

/* ------------------------------------------------------------------ loop */

static void drop_conn(int index) {
	struct lconn* lc = conns[index];
	if(lc->kind == CONN_CONTROL) {
		int acc = lc->account;
		lc->kind = CONN_NEW; /* no longer counts as online */
		lobby_log("'%s' offline", accounts[acc].name);
		notify_friends(acc);
	}
	if(lc->peer) {
		lc->peer->peer = NULL;
		lc->peer->dead = true; /* the other end of the relay goes too */
	}
	for(int i = 0; i < session_count; i++) {
		if(sessions[i].host == lc)
			sessions[i].host = NULL;
		if(sessions[i].client == lc)
			sessions[i].client = NULL;
	}
	net_conn_close(&lc->c);
	free(lc);
	conns[index] = conns[--conn_count];
}

int lobby_run(const struct lobby_config* cfg, volatile sig_atomic_t* stop) {
	config = cfg;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	t0_sec = (uint32_t)ts.tv_sec;
	srand((unsigned)time(NULL));

	account_count = friend_count = request_count = 0;
	conn_count = session_count = 0;
	data_load();

	int lfd = nsock_listen(cfg->port);
	if(lfd < 0) {
		fprintf(stderr, "lobby: cannot listen on port %u: %s\n", cfg->port,
				nsock_last_error());
		return 1;
	}
	lobby_log("listening on port %u", cfg->port);

	int* fds = NULL;
	bool* ww = NULL;
	int fds_cap = 0;

	while(!*stop) {
		uint32_t now = now_ms();

		char addr[32];
		int fd;
		while((fd = nsock_accept(lfd, addr, sizeof(addr))) >= 0) {
			struct lconn* lc = calloc(1, sizeof(*lc));
			if(!lc || !grow((void**)&conns, &conn_count, &conn_cap,
							sizeof(*conns))) {
				free(lc);
				nsock_close(fd);
				continue;
			}
			net_conn_init(&lc->c, fd, now);
			lc->kind = CONN_NEW;
			lc->account = -1;
			lc->created_ms = now;
			snprintf(lc->addr, sizeof(lc->addr), "%s", addr);
			conns[conn_count++] = lc;
		}

		for(int i = 0; i < conn_count; i++) {
			struct lconn* lc = conns[i];
			bool alive = !lc->dead && net_conn_pump(&lc->c, now);
			if(alive)
				alive = handle_frames(lc);
			if(alive && lc->kind == CONN_NEW
			   && now - lc->created_ms > LOGIN_TIMEOUT_MS)
				alive = false;
			if(!alive)
				lc->dead = true;
		}
		/* forward after all reads, then drop the dead (and their peers) */
		for(int i = 0; i < conn_count; i++)
			if(conns[i]->kind == CONN_RELAY && !conns[i]->dead)
				forward(conns[i]);
		/* flush; dead connections get one last best-effort write so a final
		 * LOGIN_FAIL / NOTICE reaches the console before the close */
		for(int i = 0; i < conn_count; i++) {
			struct lconn* lc = conns[i];
			if(!lc->c.closed && net_conn_want_write(&lc->c))
				net_conn_pump(&lc->c, now);
		}
		for(int i = 0; i < conn_count; i++)
			if(conns[i]->dead)
				drop_conn(i--);

		/* sessions whose ends never showed up */
		for(int i = 0; i < session_count; i++) {
			/* signed: created_ms may be a few ms newer than this loop's now */
			if((int32_t)(now - sessions[i].created_ms)
			   > (int32_t)SESSION_TIMEOUT_MS) {
				if(sessions[i].host)
					sessions[i].host->dead = true;
				if(sessions[i].client)
					sessions[i].client->dead = true;
				lobby_log("relay session %08x timed out", sessions[i].id);
				remove_session(sessions + i--);
			}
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
			fds[0] = lfd;
			ww[0] = false;
			for(int i = 0; i < conn_count; i++) {
				fds[i + 1] = conns[i]->c.fd;
				ww[i + 1] = net_conn_want_write(&conns[i]->c);
			}
			nsock_wait(fds, ww, n, 10);
		}
	}

	while(conn_count > 0)
		drop_conn(conn_count - 1);
	free(fds);
	free(ww);
	nsock_close(lfd);
	data_save();
	free(accounts);
	free(friends);
	free(requests);
	free(conns);
	free(sessions);
	accounts = NULL;
	friends = requests = NULL;
	conns = NULL;
	sessions = NULL;
	account_cap = friend_cap = request_cap = conn_cap = session_cap = 0;
	lobby_log("stopped");
	return 0;
}
