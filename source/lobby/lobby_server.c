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
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "../network/lobby_proto.h"
#include "../network/net_conn.h"
#include "../network/net_socket.h"
#include "../network/protocol.h"
#include "../parson/parson.h"
#include "lobby_server.h"
#include "sha256.h"

#define LOGIN_TIMEOUT_MS 10000u   /* first frame must arrive by then */
#define SESSION_TIMEOUT_MS 20000u /* both relay ends must attach by then */
#define LINK_CODE_VALID_S 600     /* a link code lives 10 minutes */
#define RELAY_MAX_PENDING (1024u * 1024u)

/* ------------------------------------------------------------ data model */

struct device {
	char id[LOBBY_ID_LEN + 1];
	char secret_hash[65];
	int accounts[LOBBY_MAX_ACCOUNTS];
	int account_count;
};

struct account {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_ACCOUNT_NAME_LEN + 1];
};

struct player {
	char id[LOBBY_ID_LEN + 1];
	char name[LOBBY_NAME_LEN + 1];
	int account;
};

struct pair {
	int a, b; /* account indices: friendship a <-> b */
};

struct link_code {
	char code[LOBBY_CODE_LEN + 1];
	int device;
	uint32_t expires_ms;
};

enum conn_kind {
	CONN_NEW,        /* waiting for LOGIN or RELAY_ATTACH */
	CONN_CONTROL,    /* logged in device */
	CONN_RELAY_WAIT, /* attached, waiting for the other end */
	CONN_RELAY,      /* raw forwarding to peer */
};

struct lconn {
	struct net_conn c;
	enum conn_kind kind;
	int device;
	char addr[32];
	uint32_t created_ms;
	/* control: the local users' players */
	int active[LOBBY_MAX_ACTIVE];
	int active_count;
	/* control: hosting for friends */
	bool hosting;
	int host_player;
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
	int host_device;
	int client_device;
	struct lconn* host;
	struct lconn* client;
	uint32_t created_ms;
};

static struct device* devices;
static int device_count, device_cap;
static struct account* accounts;
static int account_count, account_cap;
static struct player* players;
static int player_count, player_cap;
static struct pair* friendships;
static int friendship_count, friendship_cap;
static struct link_code* codes;
static int code_count, code_cap;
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

/* unpredictable numbers for link codes, session and new ids */
static void random_bytes(uint8_t* out, size_t len) {
	FILE* f = fopen("/dev/urandom", "rb");
	size_t got = f ? fread(out, 1, len, f) : 0;
	if(f)
		fclose(f);
	for(; got < len; got++)
		out[got] = (uint8_t)(rand() >> 7);
}

static uint32_t random_u32(void) {
	uint8_t b[4];
	random_bytes(b, sizeof(b));
	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16)
		| ((uint32_t)b[2] << 8) | b[3];
}

static void random_id(char out[LOBBY_ID_LEN + 1]) {
	static const char digits[] = "0123456789abcdef";
	uint8_t b[LOBBY_ID_LEN / 2];
	random_bytes(b, sizeof(b));
	for(size_t i = 0; i < sizeof(b); i++) {
		out[i * 2] = digits[b[i] >> 4];
		out[i * 2 + 1] = digits[b[i] & 0x0F];
	}
	out[LOBBY_ID_LEN] = 0;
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

static bool valid_hex(const char* s, size_t len) {
	if(strlen(s) != len)
		return false;
	for(size_t i = 0; i < len; i++)
		if(!isxdigit((unsigned char)s[i]))
			return false;
	return true;
}

static int find_device(const char* id) {
	for(int i = 0; i < device_count; i++)
		if(!strcmp(devices[i].id, id))
			return i;
	return -1;
}

static int find_account_id(const char* id) {
	for(int i = 0; i < account_count; i++)
		if(!strcmp(accounts[i].id, id))
			return i;
	return -1;
}

static int find_account_name(const char* name) {
	for(int i = 0; i < account_count; i++)
		if(!strcasecmp(accounts[i].name, name))
			return i;
	return -1;
}

static int find_player(const char* id) {
	for(int i = 0; i < player_count; i++)
		if(!strcmp(players[i].id, id))
			return i;
	return -1;
}

static int find_friendship(int a, int b) {
	for(int i = 0; i < friendship_count; i++)
		if((friendships[i].a == a && friendships[i].b == b)
		   || (friendships[i].a == b && friendships[i].b == a))
			return i;
	return -1;
}

/* players of the same account count as friends too (a family) */
static bool accounts_friends(int a, int b) {
	return a == b || find_friendship(a, b) >= 0;
}

static bool device_has_account(const struct device* d, int account) {
	for(int i = 0; i < d->account_count; i++)
		if(d->accounts[i] == account)
			return true;
	return false;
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
		JSON_Value* pv = json_value_init_array();
		for(int k = 0; k < player_count; k++) {
			if(players[k].account != i)
				continue;
			JSON_Value* p = json_value_init_object();
			json_object_set_string(json_object(p), "id", players[k].id);
			json_object_set_string(json_object(p), "name", players[k].name);
			json_array_append_value(json_array(pv), p);
		}
		json_object_set_value(json_object(e), "players", pv);
		json_array_append_value(json_array(av), e);
	}
	json_object_set_value(o, "accounts", av);

	JSON_Value* fv = json_value_init_array();
	for(int i = 0; i < friendship_count; i++) {
		JSON_Value* e = json_value_init_array();
		json_array_append_string(json_array(e), accounts[friendships[i].a].id);
		json_array_append_string(json_array(e), accounts[friendships[i].b].id);
		json_array_append_value(json_array(fv), e);
	}
	json_object_set_value(o, "friendships", fv);

	JSON_Value* dv = json_value_init_array();
	for(int i = 0; i < device_count; i++) {
		JSON_Value* e = json_value_init_object();
		json_object_set_string(json_object(e), "id", devices[i].id);
		json_object_set_string(json_object(e), "secret",
							   devices[i].secret_hash);
		JSON_Value* lv = json_value_init_array();
		for(int k = 0; k < devices[i].account_count; k++)
			json_array_append_string(json_array(lv),
									 accounts[devices[i].accounts[k]].id);
		json_object_set_value(json_object(e), "accounts", lv);
		json_array_append_value(json_array(dv), e);
	}
	json_object_set_value(o, "devices", dv);

	/* write a temporary file and rename it: a crash never leaves a half
	 * written data file */
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.tmp", config->data_file);
	if(json_serialize_to_file_pretty(root, tmp) == JSONSuccess)
		rename(tmp, config->data_file);
	json_value_free(root);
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
		if(!id || !name || !valid_hex(id, LOBBY_ID_LEN)
		   || !grow((void**)&accounts, &account_count, &account_cap,
					sizeof(*accounts)))
			continue;
		int acc = account_count++;
		snprintf(accounts[acc].id, sizeof(accounts[acc].id), "%s", id);
		snprintf(accounts[acc].name, sizeof(accounts[acc].name), "%s", name);
		JSON_Array* pa = json_object_get_array(e, "players");
		for(size_t k = 0; pa && k < json_array_get_count(pa); k++) {
			JSON_Object* p = json_array_get_object(pa, k);
			const char* pid = p ? json_object_get_string(p, "id") : NULL;
			const char* pname = p ? json_object_get_string(p, "name") : NULL;
			if(!pid || !pname || !valid_hex(pid, LOBBY_ID_LEN)
			   || !grow((void**)&players, &player_count, &player_cap,
						sizeof(*players)))
				continue;
			struct player* pl = players + player_count++;
			snprintf(pl->id, sizeof(pl->id), "%s", pid);
			snprintf(pl->name, sizeof(pl->name), "%s", pname);
			pl->account = acc;
		}
	}

	arr = json_object_get_array(o, "friendships");
	for(size_t i = 0; arr && i < json_array_get_count(arr); i++) {
		JSON_Array* p = json_array_get_array(arr, i);
		if(!p || json_array_get_count(p) != 2)
			continue;
		const char* ida = json_array_get_string(p, 0);
		const char* idb = json_array_get_string(p, 1);
		int a = ida ? find_account_id(ida) : -1;
		int b = idb ? find_account_id(idb) : -1;
		if(a < 0 || b < 0 || a == b
		   || !grow((void**)&friendships, &friendship_count, &friendship_cap,
					sizeof(*friendships)))
			continue;
		friendships[friendship_count++] = (struct pair) {a, b};
	}

	arr = json_object_get_array(o, "devices");
	for(size_t i = 0; arr && i < json_array_get_count(arr); i++) {
		JSON_Object* e = json_array_get_object(arr, i);
		const char* id = e ? json_object_get_string(e, "id") : NULL;
		const char* secret = e ? json_object_get_string(e, "secret") : NULL;
		if(!id || !secret || !valid_hex(id, LOBBY_ID_LEN)
		   || !grow((void**)&devices, &device_count, &device_cap,
					sizeof(*devices)))
			continue;
		struct device* d = devices + device_count++;
		memset(d, 0, sizeof(*d));
		snprintf(d->id, sizeof(d->id), "%s", id);
		snprintf(d->secret_hash, sizeof(d->secret_hash), "%s", secret);
		JSON_Array* la = json_object_get_array(e, "accounts");
		for(size_t k = 0; la && k < json_array_get_count(la)
			&& d->account_count < LOBBY_MAX_ACCOUNTS;
			k++) {
			const char* aid = json_array_get_string(la, k);
			int acc = aid ? find_account_id(aid) : -1;
			if(acc >= 0 && !device_has_account(d, acc))
				d->accounts[d->account_count++] = acc;
		}
	}
	json_value_free(root);
	lobby_log("loaded %d accounts, %d players, %d friendships, %d devices",
			  account_count, player_count, friendship_count, device_count);
}

/* ------------------------------------------------------------- messaging */

static struct lconn* control_of_device(int device) {
	for(int i = 0; i < conn_count; i++)
		if(conns[i]->kind == CONN_CONTROL && conns[i]->device == device
		   && !conns[i]->dead)
			return conns[i];
	return NULL;
}

/* the connection on which player p is currently active (online) */
static struct lconn* control_of_player(int p) {
	for(int i = 0; i < conn_count; i++) {
		struct lconn* lc = conns[i];
		if(lc->kind != CONN_CONTROL || lc->dead)
			continue;
		for(int k = 0; k < lc->active_count; k++)
			if(lc->active[k] == p)
				return lc;
	}
	return NULL;
}

static bool conn_has_active(const struct lconn* lc, int p) {
	for(int k = 0; k < lc->active_count; k++)
		if(lc->active[k] == p)
			return true;
	return false;
}

static void send_text(struct lconn* lc, enum lobby_msg type, const char* text) {
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)type);
	lobby_write_text(&lc->c.out, text);
	net_conn_end(&lc->c, f);
}

static void push_accounts(struct lconn* lc) {
	static struct lobby_accounts list;
	memset(&list, 0, sizeof(list));
	const struct device* d = devices + lc->device;
	for(int i = 0; i < d->account_count; i++) {
		int acc = d->accounts[i];
		struct lobby_account* la = &list.entries[list.count++];
		snprintf(la->id, sizeof(la->id), "%s", accounts[acc].id);
		snprintf(la->name, sizeof(la->name), "%s", accounts[acc].name);
		for(int k = 0; k < player_count && la->player_count < LOBBY_MAX_PLAYERS;
			k++) {
			if(players[k].account != acc)
				continue;
			struct lobby_profile* pr = &la->players[la->player_count++];
			snprintf(pr->id, sizeof(pr->id), "%s", players[k].id);
			snprintf(pr->name, sizeof(pr->name), "%s", players[k].name);
		}
	}
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_ACCOUNTS);
	lobby_write_accounts(&lc->c.out, &list);
	net_conn_end(&lc->c, f);
}

static void fill_player(struct lobby_player* out, int p) {
	memset(out, 0, sizeof(*out));
	snprintf(out->id, sizeof(out->id), "%s", players[p].id);
	snprintf(out->name, sizeof(out->name), "%s", players[p].name);
	snprintf(out->account, sizeof(out->account), "%s",
			 accounts[players[p].account].name);
	struct lconn* lc = control_of_player(p);
	out->online = lc != NULL;
	if(lc && lc->hosting && lc->host_player == p) {
		out->hosting = true;
		snprintf(out->world, sizeof(out->world), "%s", lc->world);
		out->players = lc->players;
		out->game_version = lc->game_version;
	}
}

/* friends of every active player of this connection */
static void push_friends(struct lconn* lc) {
	static struct lobby_list list;
	for(int a = 0; a < lc->active_count; a++) {
		int me = lc->active[a];
		list.count = 0;
		for(int p = 0; p < player_count && list.count < LOBBY_MAX_LIST; p++)
			if(p != me && accounts_friends(players[me].account,
										   players[p].account))
				fill_player(&list.entries[list.count++], p);
		size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_FRIENDS);
		lobby_write_friends(&lc->c.out, players[me].id, &list);
		net_conn_end(&lc->c, f);
	}
}

/* something about account acc changed (presence, hosting, players):
 * refresh every connection that has a player who can see it */
static void notify_account(int acc) {
	for(int i = 0; i < conn_count; i++) {
		struct lconn* lc = conns[i];
		if(lc->kind != CONN_CONTROL || lc->dead)
			continue;
		for(int k = 0; k < lc->active_count; k++) {
			if(accounts_friends(players[lc->active[k]].account, acc)) {
				push_friends(lc);
				break;
			}
		}
	}
}

static void notify_conn_players(const struct lconn* lc) {
	for(int k = 0; k < lc->active_count; k++)
		notify_account(players[lc->active[k]].account);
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
		id = random_u32();
	} while(id == 0 || find_session(id));
	return id;
}

/* ----------------------------------------------------------- link codes */

static void expire_codes(uint32_t now) {
	for(int i = 0; i < code_count; i++)
		if((int32_t)(now - codes[i].expires_ms) > 0)
			codes[i--] = codes[--code_count];
}

/* "K7Q-4MZ": no 0/O/1/I so it is easy to read off a TV */
static void new_code(char out[LOBBY_CODE_LEN + 1]) {
	static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
	bool taken;
	do {
		uint8_t b[6];
		random_bytes(b, sizeof(b));
		for(int i = 0, k = 0; i < LOBBY_CODE_LEN; i++)
			out[i] = i == 3 ? '-' : alphabet[b[k++] % (sizeof(alphabet) - 1)];
		out[LOBBY_CODE_LEN] = 0;
		taken = false;
		for(int i = 0; i < code_count; i++)
			if(!strcmp(codes[i].code, out))
				taken = true;
	} while(taken);
}

/* code as typed on the site: case and dash do not matter */
static int find_code(const char* typed) {
	char norm[LOBBY_CODE_LEN + 1];
	int n = 0;
	for(const char* c = typed; *c && n < LOBBY_CODE_LEN; c++) {
		if(*c == '-' || *c == ' ')
			continue;
		if(n == 3)
			norm[n++] = '-';
		norm[n++] = (char)toupper((unsigned char)*c);
	}
	norm[n] = 0;
	for(int i = 0; i < code_count; i++)
		if(!strcmp(codes[i].code, norm))
			return i;
	return -1;
}

/* -------------------------------------------------------------- handlers */

static void handle_login(struct lconn* lc, struct wire_reader* r) {
	uint16_t version;
	char id[LOBBY_ID_LEN + 1], secret[40];
	if(!lobby_read_login(r, &version, id, secret)) {
		send_text(lc, LMSG_LOGIN_FAIL, "Invalid login");
		lc->dead = true;
		return;
	}
	if(version != LOBBY_PROTO_VERSION) {
		send_text(lc, LMSG_LOGIN_FAIL, "Please update the game");
		lc->dead = true;
		return;
	}
	if(!valid_hex(id, LOBBY_ID_LEN) || !valid_hex(secret, 32)) {
		send_text(lc, LMSG_LOGIN_FAIL, "Invalid login");
		lc->dead = true;
		return;
	}

	char hash[65];
	sha256_hex(secret, strlen(secret), hash);
	int dev = find_device(id);
	if(dev >= 0) {
		if(strcmp(devices[dev].secret_hash, hash)) {
			send_text(lc, LMSG_LOGIN_FAIL,
					  "This console id belongs to another console");
			lc->dead = true;
			lobby_log("%s: wrong secret for device %s", lc->addr, id);
			return;
		}
	} else {
		if(!grow((void**)&devices, &device_count, &device_cap,
				 sizeof(*devices))) {
			lc->dead = true;
			return;
		}
		dev = device_count++;
		memset(devices + dev, 0, sizeof(*devices));
		snprintf(devices[dev].id, sizeof(devices[dev].id), "%s", id);
		snprintf(devices[dev].secret_hash, sizeof(devices[dev].secret_hash),
				 "%s", hash);
		data_save();
		lobby_log("new device %s", id);
	}

	/* one control connection per device: the newest wins */
	struct lconn* old = control_of_device(dev);
	if(old) {
		old->dead = true;
		send_text(old, LMSG_NOTICE, "Logged in from another place");
	}

	lc->kind = CONN_CONTROL;
	lc->device = dev;
	lc->active_count = 0;
	lobby_log("%s: device %s logged in", lc->addr, id);
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_LOGIN_OK);
	net_conn_end(&lc->c, f);
	push_accounts(lc);
}

static void handle_link_start(struct lconn* lc) {
	uint32_t now = now_ms();
	expire_codes(now);
	/* one pending code per device */
	for(int i = 0; i < code_count; i++)
		if(codes[i].device == lc->device)
			codes[i--] = codes[--code_count];
	if(!grow((void**)&codes, &code_count, &code_cap, sizeof(*codes)))
		return;
	/* generate before adding: new_code() compares with every listed code */
	char code[LOBBY_CODE_LEN + 1];
	new_code(code);
	struct link_code* lk = codes + code_count++;
	snprintf(lk->code, sizeof(lk->code), "%s", code);
	lk->device = lc->device;
	lk->expires_ms = now + LINK_CODE_VALID_S * 1000u;
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_LINK_CODE);
	lobby_write_link_code(&lc->c.out, lk->code, LINK_CODE_VALID_S);
	net_conn_end(&lc->c, f);
	lobby_log("device %s: link code %s", devices[lc->device].id, lk->code);
}

static void deactivate_account(struct lconn* lc, int acc) {
	int keep = 0;
	for(int k = 0; k < lc->active_count; k++)
		if(players[lc->active[k]].account != acc)
			lc->active[keep++] = lc->active[k];
	lc->active_count = keep;
	if(lc->hosting && players[lc->host_player].account == acc)
		lc->hosting = false;
}

static void handle_unlink(struct lconn* lc, struct wire_reader* r) {
	char id[LOBBY_ID_LEN + 1];
	if(!lobby_read_id(r, id))
		return;
	int acc = find_account_id(id);
	struct device* d = devices + lc->device;
	if(acc < 0 || !device_has_account(d, acc))
		return;
	int keep = 0;
	for(int i = 0; i < d->account_count; i++)
		if(d->accounts[i] != acc)
			d->accounts[keep++] = d->accounts[i];
	d->account_count = keep;
	data_save();
	deactivate_account(lc, acc);
	push_accounts(lc);
	push_friends(lc);
	notify_account(acc);
	lobby_log("device %s: unlinked account '%s'", d->id, accounts[acc].name);
}

static void handle_activate(struct lconn* lc, struct wire_reader* r) {
	char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1];
	int count;
	if(!lobby_read_activate(r, &count, ids))
		return;
	/* the accounts whose friends must hear about the change: before ... */
	int touched[2 * LOBBY_MAX_ACTIVE], touched_count = 0;
	for(int k = 0; k < lc->active_count; k++)
		touched[touched_count++] = players[lc->active[k]].account;

	const struct device* d = devices + lc->device;
	lc->active_count = 0;
	for(int i = 0; i < count; i++) {
		int p = find_player(ids[i]);
		/* only players of accounts linked to this device, no duplicates */
		if(p < 0 || !device_has_account(d, players[p].account)
		   || conn_has_active(lc, p))
			continue;
		/* a player is online on one device only: the newest wins */
		struct lconn* other = control_of_player(p);
		if(other && other != lc) {
			int keep = 0;
			for(int k = 0; k < other->active_count; k++)
				if(other->active[k] != p)
					other->active[keep++] = other->active[k];
			other->active_count = keep;
			if(other->hosting && other->host_player == p)
				other->hosting = false;
			send_text(other, LMSG_NOTICE, "Player is now online elsewhere");
			push_friends(other);
		}
		lc->active[lc->active_count++] = p;
		touched[touched_count++] = players[p].account; /* ... and after */
	}
	if(lc->hosting && !conn_has_active(lc, lc->host_player))
		lc->hosting = false;

	push_friends(lc);
	for(int i = 0; i < touched_count; i++)
		notify_account(touched[i]);
}

static void handle_host_start(struct lconn* lc, struct wire_reader* r) {
	char pid[LOBBY_ID_LEN + 1], world[48];
	uint16_t n, version;
	if(!lobby_read_host_start(r, pid, world, sizeof(world), &n, &version))
		return;
	int p = find_player(pid);
	if(p < 0 || !conn_has_active(lc, p))
		return;
	bool changed = !lc->hosting || lc->host_player != p;
	lc->hosting = true;
	lc->host_player = p;
	snprintf(lc->world, sizeof(lc->world), "%s", world);
	lc->players = n;
	lc->game_version = version;
	if(changed)
		lobby_log("'%s' hosts '%s'", players[p].name, world);
	notify_account(players[p].account);
}

static void handle_join(struct lconn* lc, struct wire_reader* r) {
	char pid[LOBBY_ID_LEN + 1], hid[LOBBY_ID_LEN + 1];
	if(!lobby_read_join(r, pid, hid))
		return;
	int me = find_player(pid);
	int host = find_player(hid);
	if(me < 0 || !conn_has_active(lc, me)) {
		send_text(lc, LMSG_JOIN_FAIL, "Pick an online player first");
		return;
	}
	if(host < 0
	   || !accounts_friends(players[me].account, players[host].account)) {
		send_text(lc, LMSG_JOIN_FAIL, "Not a friend");
		return;
	}
	struct lconn* hc = control_of_player(host);
	if(!hc || !hc->hosting || hc->host_player != host) {
		send_text(lc, LMSG_JOIN_FAIL, "The world is not open any more");
		return;
	}
	if(hc == lc) {
		send_text(lc, LMSG_JOIN_FAIL, "That world runs on this console");
		return;
	}
	if(!grow((void**)&sessions, &session_count, &session_cap,
			 sizeof(*sessions)))
		return;
	struct session* s = sessions + session_count++;
	s->id = new_session_id();
	s->host_device = hc->device;
	s->client_device = lc->device;
	s->host = s->client = NULL;
	s->created_ms = now_ms();

	size_t f = net_conn_begin(&hc->c, (enum proto_msg)LMSG_RELAY_OPEN);
	lobby_write_session(&hc->c.out, s->id, players[me].name);
	net_conn_end(&hc->c, f);
	f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_JOIN_SESSION);
	lobby_write_session(&lc->c.out, s->id, players[host].name);
	net_conn_end(&lc->c, f);
	lobby_log("relay session %08x: %s -> %s", s->id, players[me].name,
			  players[host].name);
}

static void handle_attach(struct lconn* lc, struct wire_reader* r) {
	uint32_t sid;
	enum lobby_role role;
	char id[LOBBY_ID_LEN + 1], secret[40];
	struct session* s = NULL;
	int dev = -1;
	if(lobby_read_attach(r, &sid, &role, id, secret)) {
		s = find_session(sid);
		dev = find_device(id);
	} else {
		secret[0] = 0;
	}
	char hash[65];
	sha256_hex(secret, strlen(secret), hash);
	bool ok = s && dev >= 0 && !strcmp(devices[dev].secret_hash, hash)
		&& ((role == LOBBY_ROLE_HOST && dev == s->host_device && !s->host)
			|| (role == LOBBY_ROLE_CLIENT && dev == s->client_device
				&& !s->client));
	if(!ok) {
		lc->dead = true;
		return;
	}

	lc->kind = CONN_RELAY_WAIT;
	lc->device = dev;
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
				case LMSG_LINK_START: handle_link_start(lc); break;
				case LMSG_UNLINK: handle_unlink(lc, &r); break;
				case LMSG_ACTIVATE: handle_activate(lc, &r); break;
				case LMSG_HOST_START: handle_host_start(lc, &r); break;
				case LMSG_HOST_STOP:
					if(lc->hosting) {
						lc->hosting = false;
						notify_account(players[lc->host_player].account);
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

/* ------------------------------------------------------- admin commands */

/* One command per line, from the site's API (later) and the tests:
 *   account <name>                   create an account
 *   player <account> <name>          add a player to an account
 *   friend <account> <account>       befriend two accounts
 *   unfriend <account> <account>
 *   link <code> <account>            confirm a code shown on a device
 * Account names contain no spaces. */
static void admin_command(char* line) {
	char* argv[4];
	int argc = 0;
	for(char* t = strtok(line, " \t\r\n"); t && argc < 4;
		t = strtok(NULL, " \t\r\n"))
		argv[argc++] = t;
	if(argc == 0)
		return;

	if(!strcmp(argv[0], "account") && argc == 2) {
		if(find_account_name(argv[1]) >= 0) {
			lobby_log("admin: account '%s' exists", argv[1]);
			return;
		}
		if(!grow((void**)&accounts, &account_count, &account_cap,
				 sizeof(*accounts)))
			return;
		struct account* a = accounts + account_count++;
		random_id(a->id);
		snprintf(a->name, sizeof(a->name), "%s", argv[1]);
		data_save();
		lobby_log("admin: account '%s' created (%s)", a->name, a->id);
	} else if(!strcmp(argv[0], "player") && argc == 3) {
		int acc = find_account_name(argv[1]);
		if(acc < 0 || !grow((void**)&players, &player_count, &player_cap,
							sizeof(*players))) {
			lobby_log("admin: no account '%s'", argv[1]);
			return;
		}
		struct player* p = players + player_count++;
		random_id(p->id);
		snprintf(p->name, sizeof(p->name), "%s", argv[2]);
		p->account = acc;
		data_save();
		for(int i = 0; i < conn_count; i++)
			if(conns[i]->kind == CONN_CONTROL
			   && device_has_account(devices + conns[i]->device, acc))
				push_accounts(conns[i]);
		notify_account(acc);
		lobby_log("admin: player '%s' added to '%s'", p->name,
				  accounts[acc].name);
	} else if((!strcmp(argv[0], "friend") || !strcmp(argv[0], "unfriend"))
			  && argc == 3) {
		int a = find_account_name(argv[1]), b = find_account_name(argv[2]);
		if(a < 0 || b < 0 || a == b) {
			lobby_log("admin: bad accounts");
			return;
		}
		int fr = find_friendship(a, b);
		if(argv[0][0] == 'f' && fr < 0
		   && grow((void**)&friendships, &friendship_count, &friendship_cap,
				   sizeof(*friendships)))
			friendships[friendship_count++] = (struct pair) {a, b};
		else if(argv[0][0] == 'u' && fr >= 0)
			friendships[fr] = friendships[--friendship_count];
		data_save();
		notify_account(a);
		notify_account(b);
		lobby_log("admin: %s '%s' '%s'", argv[0], accounts[a].name,
				  accounts[b].name);
	} else if(!strcmp(argv[0], "link") && argc == 3) {
		expire_codes(now_ms());
		int ci = find_code(argv[1]);
		int acc = find_account_name(argv[2]);
		if(ci < 0 || acc < 0) {
			lobby_log("admin: unknown code or account");
			return;
		}
		struct device* d = devices + codes[ci].device;
		codes[ci] = codes[--code_count];
		if(!device_has_account(d, acc)) {
			if(d->account_count >= LOBBY_MAX_ACCOUNTS) {
				lobby_log("admin: device %s has too many accounts", d->id);
				return;
			}
			d->accounts[d->account_count++] = acc;
			data_save();
		}
		struct lconn* lc = control_of_device((int)(d - devices));
		if(lc) {
			push_accounts(lc);
			char msg[64];
			snprintf(msg, sizeof(msg), "Account %s linked", accounts[acc].name);
			send_text(lc, LMSG_NOTICE, msg);
		}
		lobby_log("admin: device %s linked to '%s'", d->id, accounts[acc].name);
	} else {
		lobby_log("admin: unknown command '%s'", argv[0]);
	}
}

static void admin_poll(char* buf, size_t* len, size_t cap) {
	if(config->admin_fd < 0)
		return;
	/* never let an idle command source stall the loop */
	int flags = fcntl(config->admin_fd, F_GETFL, 0);
	if(flags >= 0 && !(flags & O_NONBLOCK))
		fcntl(config->admin_fd, F_SETFL, flags | O_NONBLOCK);
	ssize_t n = read(config->admin_fd, buf + *len, cap - 1 - *len);
	if(n <= 0)
		return;
	*len += (size_t)n;
	buf[*len] = 0;
	char* start = buf;
	char* nl;
	while((nl = strchr(start, '\n'))) {
		*nl = 0;
		admin_command(start);
		start = nl + 1;
	}
	*len = strlen(start);
	memmove(buf, start, *len + 1);
	if(*len >= cap - 1)
		*len = 0; /* overlong line: drop it */
}

/* ------------------------------------------------------------------ loop */

static void drop_conn(int index) {
	struct lconn* lc = conns[index];
	if(lc->kind == CONN_CONTROL) {
		lc->kind = CONN_NEW; /* no longer counts as online */
		lobby_log("device %s offline", devices[lc->device].id);
		notify_conn_players(lc);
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

	device_count = account_count = player_count = friendship_count = 0;
	code_count = conn_count = session_count = 0;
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
	char admin_buf[1024];
	size_t admin_len = 0;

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
			lc->device = -1;
			lc->created_ms = now;
			snprintf(lc->addr, sizeof(lc->addr), "%s", addr);
			conns[conn_count++] = lc;
		}

		admin_poll(admin_buf, &admin_len, sizeof(admin_buf));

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
		 * LOGIN_FAIL / NOTICE reaches the device before the close */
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

		int n = conn_count + 2;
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
			int k = 0;
			fds[k] = lfd;
			ww[k++] = false;
			if(cfg->admin_fd >= 0) {
				fds[k] = cfg->admin_fd;
				ww[k++] = false;
			}
			for(int i = 0; i < conn_count; i++) {
				fds[k] = conns[i]->c.fd;
				ww[k++] = net_conn_want_write(&conns[i]->c);
			}
			nsock_wait(fds, ww, k, 10);
		}
	}

	while(conn_count > 0)
		drop_conn(conn_count - 1);
	free(fds);
	free(ww);
	nsock_close(lfd);
	data_save();
	free(devices);
	free(accounts);
	free(players);
	free(friendships);
	free(codes);
	free(conns);
	free(sessions);
	devices = NULL;
	accounts = NULL;
	players = NULL;
	friendships = NULL;
	codes = NULL;
	conns = NULL;
	sessions = NULL;
	device_cap = account_cap = player_cap = friendship_cap = 0;
	code_cap = conn_cap = session_cap = 0;
	lobby_log("stopped");
	return 0;
}
