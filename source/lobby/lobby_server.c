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

#include <arpa/inet.h>
#include <ctype.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../network/lobby_proto.h"
#include "../network/net_conn.h"
#include "../network/net_socket.h"
#include "../network/net_tls.h"
#include "../network/protocol.h"
#include "../parson/parson.h"
#include "lobby_server.h"
#include "sha256.h"

#define LOGIN_TIMEOUT_MS 10000u   /* first frame must arrive by then */
#define SESSION_TIMEOUT_MS 20000u /* both relay ends must attach by then */
#define LINK_CODE_VALID_S 600     /* a link code lives 10 minutes */
#define RELAY_MAX_PENDING (1024u * 1024u)
#define RELAY_CLOSE_MS 5000u /* the peer of a closed relay end may flush */
#define CERT_CHECK_MS 60000u /* look for a renewed certificate once a minute */
#define TLS_HANDSHAKE_BYTE 0x16

/* ------------------------------------------------------------ data model */

struct device {
	char id[LOBBY_ID_LEN + 1];
	char secret_hash[65];
	int accounts[LOBBY_MAX_ACCOUNTS];
	int account_count;
	int64_t last_seen; /* unix time of the last login or logout, 0 = never */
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

/* a deleted player: consoles ask for these to clean up their worlds */
struct tombstone {
	char id[LOBBY_ID_LEN + 1];
	char account[LOBBY_ID_LEN + 1]; /* id of the account it belonged to */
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
	/* the first byte decided between TLS and an old game in plain text */
	bool tls_decided;
	bool tls_logged;     /* handshake time written to the log */
	uint64_t relayed;    /* relay: bytes forwarded from this end */
	uint32_t relay_ms;   /* relay: when both ends were connected */
	bool relay_host;     /* relay: this is the host's end */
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
	/* the other end went away: close once our output is sent */
	bool closing;
	uint32_t closing_ms;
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
static struct tombstone* tombstones;
static int tombstone_count, tombstone_cap;
static struct link_code* codes;
static int code_count, code_cap;
static struct lconn** conns;
static int conn_count, conn_cap;
static struct session* sessions;
static int session_count, session_cap;

static const struct lobby_config* config;
static struct net_tls_server* tls_server;
static volatile sig_atomic_t reload_requested;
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

static struct tombstone* find_tombstone(const char* id) {
	for(int i = 0; i < tombstone_count; i++)
		if(!strcmp(tombstones[i].id, id))
			return tombstones + i;
	return NULL;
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
		json_object_set_number(json_object(e), "last_seen",
							   (double)devices[i].last_seen);
		json_array_append_value(json_array(dv), e);
	}
	json_object_set_value(o, "devices", dv);

	JSON_Value* tv = json_value_init_array();
	for(int i = 0; i < tombstone_count; i++) {
		JSON_Value* e = json_value_init_object();
		json_object_set_string(json_object(e), "id", tombstones[i].id);
		json_object_set_string(json_object(e), "account",
							   tombstones[i].account);
		json_array_append_value(json_array(tv), e);
	}
	json_object_set_value(o, "deleted", tv);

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
		d->last_seen = (int64_t)json_object_get_number(e, "last_seen");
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

	arr = json_object_get_array(o, "deleted");
	for(size_t i = 0; arr && i < json_array_get_count(arr); i++) {
		JSON_Object* e = json_array_get_object(arr, i);
		const char* id = e ? json_object_get_string(e, "id") : NULL;
		const char* acc = e ? json_object_get_string(e, "account") : NULL;
		if(!id || !acc || !valid_hex(id, LOBBY_ID_LEN)
		   || !grow((void**)&tombstones, &tombstone_count, &tombstone_cap,
					sizeof(*tombstones)))
			continue;
		struct tombstone* t = tombstones + tombstone_count++;
		snprintf(t->id, sizeof(t->id), "%s", id);
		snprintf(t->account, sizeof(t->account), "%s", acc);
	}
	json_value_free(root);
	lobby_log("loaded %d accounts, %d players, %d friendships, %d devices, "
			  "%d deleted players",
			  account_count, player_count, friendship_count, device_count,
			  tombstone_count);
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

/* hosting friends first, then online, then offline: when a list is too
 * long for LOBBY_MAX_LIST, offline friends are the ones left out */
static int friend_rank(const struct lobby_player* p) {
	return p->hosting ? 0 : p->online ? 1 : 2;
}

/* friends of every active player of this connection */
static void push_friends(struct lconn* lc) {
	static struct lobby_list list;
	for(int a = 0; a < lc->active_count; a++) {
		int me = lc->active[a];
		/* one pass per rank keeps the order stable within a rank */
		list.count = 0;
		for(int rank = 0; rank < 3; rank++) {
			for(int p = 0; p < player_count && list.count < LOBBY_MAX_LIST;
				p++) {
				if(p == me
				   || !accounts_friends(players[me].account, players[p].account))
					continue;
				struct lobby_player* e = &list.entries[list.count];
				fill_player(e, p);
				if(friend_rank(e) == rank)
					list.count++;
			}
		}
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
	devices[dev].last_seen = (int64_t)time(NULL);
	data_save();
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

/* remove the link between a device and an account (from the device itself
 * or from the web site) */
static void device_unlink(int dev, int acc) {
	struct device* d = devices + dev;
	int keep = 0;
	for(int i = 0; i < d->account_count; i++)
		if(d->accounts[i] != acc)
			d->accounts[keep++] = d->accounts[i];
	d->account_count = keep;
	data_save();
	struct lconn* lc = control_of_device(dev);
	if(lc) {
		deactivate_account(lc, acc);
		push_accounts(lc);
		push_friends(lc);
	}
	notify_account(acc);
	lobby_log("device %s: unlinked account '%s'", d->id, accounts[acc].name);
}

static void handle_unlink(struct lconn* lc, struct wire_reader* r) {
	char id[LOBBY_ID_LEN + 1];
	if(!lobby_read_id(r, id))
		return;
	int acc = find_account_id(id);
	if(acc < 0 || !device_has_account(devices + lc->device, acc))
		return;
	device_unlink(lc->device, acc);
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
	char ids[LOBBY_MAX_ACTIVE][LOBBY_ID_LEN + 1], hid[LOBBY_ID_LEN + 1];
	int count;
	if(!lobby_read_join(r, &count, ids, hid))
		return;
	/* online only account players play: every slot of the joining console
	 * must be one that is active on it */
	for(int i = 0; i < count; i++) {
		int p = find_player(ids[i]);
		if(p < 0 || !conn_has_active(lc, p)) {
			send_text(lc, LMSG_JOIN_FAIL,
					  "Only account players can play online");
			return;
		}
	}
	int me = find_player(ids[0]);
	int host = find_player(hid);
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

static void handle_player_request(struct lconn* lc, uint8_t type,
								  struct wire_reader* r);

/* which of these players were deleted? (a console cleaning up a world) */
static void handle_deleted_query(struct lconn* lc, struct wire_reader* r) {
	char ids[LOBBY_MAX_QUERY][LOBBY_ID_LEN + 1];
	struct lobby_deleted found[LOBBY_MAX_QUERY];
	int count, n = 0;
	if(!lobby_read_ids(r, &count, ids, LOBBY_MAX_QUERY))
		return;
	for(int i = 0; i < count; i++) {
		const struct tombstone* t = find_tombstone(ids[i]);
		if(!t)
			continue;
		snprintf(found[n].id, sizeof(found[n].id), "%s", t->id);
		snprintf(found[n].account, sizeof(found[n].account), "%s", t->account);
		n++;
	}
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_DELETED_RESULT);
	lobby_write_deleted(&lc->c.out, n, found);
	net_conn_end(&lc->c, f);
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
	lc->relay_host = role == LOBBY_ROLE_HOST;
	if(role == LOBBY_ROLE_HOST)
		s->host = lc;
	else
		s->client = lc;

	if(s->host && s->client) {
		s->host->peer = s->client;
		s->client->peer = s->host;
		s->host->kind = s->client->kind = CONN_RELAY;
		s->host->relay_ms = s->client->relay_ms = now_ms();
		lobby_log("relay session %08x connected", sid);
		remove_session(s);
	}
}

/* returns false if the connection must be dropped */
/* Every connection starts with TLS; an old game (protocol 3 and older)
 * talks plain text right away and gets a plain answer it can show. */
static bool decide_tls(struct lconn* lc) {
	uint8_t first;
	int n = nsock_peek(lc->c.fd, &first, 1);
	if(n == NSOCK_WOULD_BLOCK)
		return true;
	if(n == NSOCK_CLOSED)
		return false;
	lc->tls_decided = true;
	if(first != TLS_HANDSHAKE_BYTE) {
		/* the next pump reads its login away and sends this before the
		 * close (unread data would reset the connection first) */
		send_text(lc, LMSG_LOGIN_FAIL, "Please update CavEX");
		lobby_log("%s: old game without TLS", lc->addr);
		return false;
	}
	lc->c.tls = net_tls_accept(tls_server, lc->c.fd);
	return lc->c.tls != NULL;
}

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
				case LMSG_DELETED_QUERY: handle_deleted_query(lc, &r); break;
				case LMSG_PLAYER_CREATE:
				case LMSG_PLAYER_RENAME:
				case LMSG_PLAYER_DECOUPLE:
				case LMSG_PLAYER_DELETE:
					handle_player_request(lc, type, &r);
					break;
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
	lc->relayed += avail;
}

/* ------------------------------------------------------- admin commands */

/* The admin port listens on 127.0.0.1 only: just programs on the lobby's
 * own machine (the web site) reach it. The site checks who is logged in and
 * asks only for that person's account. One command per line, each answered
 * with one line of JSON: {"ok":true,...} or {"ok":false,"error":"..."}.
 * Accounts are named by their name (no spaces), players by their id.
 *   account <name>                 create an account -> "id"
 *   player <account> <name>        add a player (the name may have spaces;
 *                                  unique within the account, any case)
 *   rename <player id> <name>
 *   delete <player id>             (leaves a tombstone, see DELETED_QUERY)
 *   delete-account <account>       account, its players (no tombstones),
 *                                  friendships and console links
 *   friend <account> <account>     befriend two accounts
 *   unfriend <account> <account>
 *   link <code> <account>          confirm a code shown on a console
 *   unlink <account> <console id>
 *   players <account>              the account's players, with presence
 *   friends <account>              befriended accounts and their players
 *   consoles <account>             linked consoles (online, last_seen as
 *                                  unix time, who plays there)
 *   accounts                       all account names */

#define ADMIN_MAX_CLIENTS 8
#define ADMIN_LINE_MAX 512
#define ADMIN_IDLE_MS 30000u

static bool admin_fail(JSON_Object* out, const char* error) {
	json_object_set_boolean(out, "ok", 0);
	json_object_set_string(out, "error", error);
	return false;
}

static void admin_ok(JSON_Object* out) {
	json_object_set_boolean(out, "ok", 1);
}

static bool valid_account_name(const char* s) {
	size_t n = strlen(s);
	if(n == 0 || n > LOBBY_ACCOUNT_NAME_LEN)
		return false;
	for(; *s; s++)
		if(!isalnum((unsigned char)*s) && *s != '_' && *s != '-' && *s != '.')
			return false;
	return true;
}

/* printable ASCII only: the game's font has nothing else */
static bool valid_player_name(const char* s) {
	size_t n = strlen(s);
	if(n == 0 || n > LOBBY_NAME_LEN)
		return false;
	for(; *s; s++)
		if((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7E)
			return false;
	return true;
}

static int account_player_count(int acc) {
	int n = 0;
	for(int i = 0; i < player_count; i++)
		if(players[i].account == acc)
			n++;
	return n;
}

/* player names are unique within an account (any case), so "name
 * (account)" names one player everywhere; except = a player to ignore (the
 * one being renamed), -1 = none */
static bool account_has_name(int acc, const char* name, int except) {
	for(int i = 0; i < player_count; i++)
		if(i != except && players[i].account == acc
		   && !strcasecmp(players[i].name, name))
			return true;
	return false;
}

static JSON_Value* player_json(int p) {
	struct lobby_player lp;
	fill_player(&lp, p);
	JSON_Value* v = json_value_init_object();
	JSON_Object* o = json_object(v);
	json_object_set_string(o, "id", lp.id);
	json_object_set_string(o, "name", lp.name);
	json_object_set_boolean(o, "online", lp.online);
	if(lp.hosting) {
		json_object_set_string(o, "hosting", lp.world);
		json_object_set_number(o, "players", lp.players);
	} else {
		json_object_set_null(o, "hosting");
	}
	return v;
}

static JSON_Value* account_players_json(int acc) {
	JSON_Value* v = json_value_init_array();
	for(int p = 0; p < player_count; p++)
		if(players[p].account == acc)
			json_array_append_value(json_array(v), player_json(p));
	return v;
}

/* the account's players changed: its consoles get the new list, friends
 * the new presence */
static void account_changed(int acc) {
	for(int i = 0; i < conn_count; i++)
		if(conns[i]->kind == CONN_CONTROL && !conns[i]->dead
		   && device_has_account(devices + conns[i]->device, acc))
			push_accounts(conns[i]);
	notify_account(acc);
}

/* players are kept in order, so the indices above p move down by one;
 * no saving, no notifications (callers do that once) */
static void drop_player(int p) {
	for(int i = 0; i < conn_count; i++) {
		struct lconn* lc = conns[i];
		if(lc->kind != CONN_CONTROL)
			continue;
		int keep = 0;
		for(int k = 0; k < lc->active_count; k++) {
			int a = lc->active[k];
			if(a != p)
				lc->active[keep++] = a > p ? a - 1 : a;
		}
		lc->active_count = keep;
		if(lc->host_player == p)
			lc->hosting = false;
		else if(lc->host_player > p)
			lc->host_player--;
	}
	memmove(players + p, players + p + 1,
			sizeof(*players) * (size_t)(player_count - p - 1));
	player_count--;
}

/* delete a player for good: consoles learn about it through the tombstone
 * and turn its items into a chest in their worlds */
static void delete_player(int p) {
	int acc = players[p].account;
	if(!find_tombstone(players[p].id)
	   && grow((void**)&tombstones, &tombstone_count, &tombstone_cap,
			   sizeof(*tombstones))) {
		struct tombstone* t = tombstones + tombstone_count++;
		snprintf(t->id, sizeof(t->id), "%s", players[p].id);
		snprintf(t->account, sizeof(t->account), "%s", accounts[acc].id);
	}
	drop_player(p);
	data_save();
	account_changed(acc);
}

/* remove an account with everything that hangs on it: its players (no
 * tombstones - they live on as local players on the consoles), its
 * friendships and its links to consoles */
static void delete_account(int acc) {
	/* who has to hear about it, as account indices before the removal */
	bool* notify = calloc((size_t)account_count, sizeof(bool));
	for(int i = 0; i < friendship_count; i++) {
		if(friendships[i].a == acc && notify)
			notify[friendships[i].b] = true;
		if(friendships[i].b == acc && notify)
			notify[friendships[i].a] = true;
	}

	for(int p = player_count - 1; p >= 0; p--)
		if(players[p].account == acc)
			drop_player(p);
	for(int i = 0; i < friendship_count; i++)
		if(friendships[i].a == acc || friendships[i].b == acc)
			friendships[i--] = friendships[--friendship_count];
	bool* linked = calloc((size_t)(device_count ? device_count : 1),
						  sizeof(bool));
	for(int d = 0; d < device_count; d++) {
		struct device* dev = devices + d;
		int keep = 0;
		for(int k = 0; k < dev->account_count; k++) {
			if(dev->accounts[k] == acc) {
				if(linked)
					linked[d] = true;
				continue;
			}
			dev->accounts[keep++] = dev->accounts[k];
		}
		dev->account_count = keep;
	}

	/* the account array stays in order: indices above acc move down */
	lobby_log("admin: account '%s' deleted", accounts[acc].name);
	memmove(accounts + acc, accounts + acc + 1,
			sizeof(*accounts) * (size_t)(account_count - acc - 1));
	account_count--;
	for(int p = 0; p < player_count; p++)
		if(players[p].account > acc)
			players[p].account--;
	for(int i = 0; i < friendship_count; i++) {
		if(friendships[i].a > acc)
			friendships[i].a--;
		if(friendships[i].b > acc)
			friendships[i].b--;
	}
	for(int d = 0; d < device_count; d++)
		for(int k = 0; k < devices[d].account_count; k++)
			if(devices[d].accounts[k] > acc)
				devices[d].accounts[k]--;
	data_save();

	for(int i = 0; i < conn_count; i++) {
		struct lconn* lc = conns[i];
		if(lc->kind == CONN_CONTROL && !lc->dead && linked
		   && linked[lc->device]) {
			push_accounts(lc);
			push_friends(lc);
		}
	}
	for(int a = 0; notify && a <= account_count; a++)
		if(notify[a] && a != acc)
			notify_account(a > acc ? a - 1 : a);
	free(notify);
	free(linked);
}

/* ----------------------------------------------- creating and renaming */

/* add a player to account acc. id: the id a console picked for it (kept so
 * its saves stay valid), or NULL for a new one. index gets its index. The
 * same rules hold for the web site and for consoles. */
static enum lobby_player_result create_player(int acc, const char* id,
											  const char* name, int* index) {
	if(id && (!valid_hex(id, LOBBY_ID_LEN) || find_player(id) >= 0))
		return LPR_ID_TAKEN;
	if(id && find_tombstone(id))
		return LPR_DELETED;
	if(!valid_player_name(name))
		return LPR_BAD_NAME;
	if(account_player_count(acc) >= LOBBY_MAX_PLAYERS)
		return LPR_FULL;
	if(account_has_name(acc, name, -1))
		return LPR_NAME_TAKEN;
	if(!grow((void**)&players, &player_count, &player_cap, sizeof(*players)))
		return LPR_FULL; /* out of memory: no room either */

	struct player* p = players + player_count;
	if(id) {
		snprintf(p->id, sizeof(p->id), "%s", id);
	} else {
		do
			random_id(p->id);
		while(find_player(p->id) >= 0 || find_tombstone(p->id));
	}
	snprintf(p->name, sizeof(p->name), "%s", name);
	p->account = acc;
	*index = player_count++;
	data_save();
	account_changed(acc);
	lobby_log("player '%s' added to '%s'", p->name, accounts[acc].name);
	return LPR_OK;
}

static enum lobby_player_result rename_player(int p, const char* name) {
	if(!valid_player_name(name))
		return LPR_BAD_NAME;
	if(account_has_name(players[p].account, name, p))
		return LPR_NAME_TAKEN;
	lobby_log("player '%s' renamed to '%s'", players[p].name, name);
	snprintf(players[p].name, sizeof(players[p].name), "%s", name);
	data_save();
	account_changed(players[p].account);
	return LPR_OK;
}

/* the admin port's words for a result (the web site relies on them) */
static const char* player_result_text(enum lobby_player_result r) {
	switch(r) {
		case LPR_OK: return "ok";
		case LPR_ID_TAKEN: return "id taken";
		case LPR_DELETED: return "deleted";
		case LPR_NAME_TAKEN: return "name taken";
		case LPR_FULL: return "too many players";
		case LPR_NOT_LINKED: return "console not linked";
		case LPR_BAD_NAME: return "bad player name";
		case LPR_NO_SUCH_PLAYER: return "no such player";
	}
	return "error";
}

static void send_player_result(struct lconn* lc, uint8_t request,
							   const char* id, enum lobby_player_result res) {
	size_t f = net_conn_begin(&lc->c, (enum proto_msg)LMSG_PLAYER_RESULT);
	lobby_write_player_result(&lc->c.out, request, id, (uint8_t)res);
	net_conn_end(&lc->c, f);
}

/* LMSG_PLAYER_*: a console manages the players of its accounts */
static void handle_player_request(struct lconn* lc, uint8_t type,
								  struct wire_reader* r) {
	const struct device* d = devices + lc->device;
	char account[LOBBY_ID_LEN + 1] = "";
	char id[LOBBY_ID_LEN + 2] = "";
	char name[LOBBY_NAME_LEN + 2] = "";
	bool ok;
	switch(type) {
		case LMSG_PLAYER_CREATE:
			ok = lobby_read_player_create(r, account, id, name);
			break;
		case LMSG_PLAYER_RENAME: ok = lobby_read_player_rename(r, id, name); break;
		default: ok = lobby_read_id(r, id); break;
	}
	if(!ok)
		return;

	enum lobby_player_result res;
	if(type == LMSG_PLAYER_CREATE) {
		int acc = find_account_id(account);
		int p;
		res = acc < 0 || !device_has_account(d, acc)
			? LPR_NOT_LINKED
			: create_player(acc, id, name, &p);
	} else {
		int p = find_player(id);
		if(p < 0)
			res = LPR_NO_SUCH_PLAYER;
		else if(!device_has_account(d, players[p].account))
			res = LPR_NOT_LINKED;
		else if(type == LMSG_PLAYER_RENAME)
			res = rename_player(p, name);
		else if(type == LMSG_PLAYER_DELETE) {
			lobby_log("device %s: player '%s' deleted", d->id, players[p].name);
			delete_player(p);
			res = LPR_OK;
		} else {
			/* decouple: the player lives on as a local player of this
			 * console only, so no tombstone. The answer goes out before the
			 * new account list: the console takes the player over while it
			 * still knows its name. */
			int acc = players[p].account;
			lobby_log("device %s: player '%s' decoupled", d->id,
					  players[p].name);
			send_player_result(lc, type, id, LPR_OK);
			drop_player(p);
			data_save();
			account_changed(acc);
			return;
		}
	}
	send_player_result(lc, type, id, res);
}

static char* next_token(char** s) {
	while(**s == ' ' || **s == '\t')
		(*s)++;
	if(!**s)
		return NULL;
	char* start = *s;
	while(**s && **s != ' ' && **s != '\t')
		(*s)++;
	if(**s)
		*(*s)++ = 0;
	return start;
}

/* the rest of the line, trimmed */
static char* rest_of_line(char** s) {
	while(**s == ' ' || **s == '\t')
		(*s)++;
	char* start = *s;
	size_t n = strlen(start);
	while(n > 0 && (start[n - 1] == ' ' || start[n - 1] == '\t'))
		start[--n] = 0;
	*s += n;
	return start;
}

static bool admin_command(char* line, JSON_Object* out) {
	char* s = line;
	char* cmd = next_token(&s);
	if(!cmd)
		return admin_fail(out, "empty command");

	if(!strcmp(cmd, "account")) {
		char* name = next_token(&s);
		if(!name || !valid_account_name(name))
			return admin_fail(out, "bad account name");
		if(find_account_name(name) >= 0)
			return admin_fail(out, "account exists");
		if(!grow((void**)&accounts, &account_count, &account_cap,
				 sizeof(*accounts)))
			return admin_fail(out, "out of memory");
		struct account* a = accounts + account_count++;
		random_id(a->id);
		snprintf(a->name, sizeof(a->name), "%s", name);
		data_save();
		lobby_log("admin: account '%s' created (%s)", a->name, a->id);
		admin_ok(out);
		json_object_set_string(out, "id", a->id);
		return true;
	}

	if(!strcmp(cmd, "player")) {
		char* an = next_token(&s);
		int acc = an ? find_account_name(an) : -1;
		char* name = rest_of_line(&s);
		if(acc < 0)
			return admin_fail(out, "no such account");
		int p;
		enum lobby_player_result res = create_player(acc, NULL, name, &p);
		if(res != LPR_OK)
			return admin_fail(out, player_result_text(res));
		admin_ok(out);
		json_object_set_string(out, "id", players[p].id);
		return true;
	}

	if(!strcmp(cmd, "rename")) {
		char* pid = next_token(&s);
		int p = pid ? find_player(pid) : -1;
		char* name = rest_of_line(&s);
		if(p < 0)
			return admin_fail(out, "no such player");
		enum lobby_player_result res = rename_player(p, name);
		if(res != LPR_OK)
			return admin_fail(out, player_result_text(res));
		admin_ok(out);
		return true;
	}

	if(!strcmp(cmd, "delete")) {
		char* pid = next_token(&s);
		int p = pid ? find_player(pid) : -1;
		if(p < 0)
			return admin_fail(out, "no such player");
		lobby_log("admin: player '%s' deleted", players[p].name);
		delete_player(p);
		admin_ok(out);
		return true;
	}

	if(!strcmp(cmd, "delete-account")) {
		char* an = next_token(&s);
		int acc = an ? find_account_name(an) : -1;
		if(acc < 0)
			return admin_fail(out, "no such account");
		delete_account(acc);
		admin_ok(out);
		return true;
	}

	if(!strcmp(cmd, "friend") || !strcmp(cmd, "unfriend")) {
		char* na = next_token(&s);
		char* nb = next_token(&s);
		int a = na ? find_account_name(na) : -1;
		int b = nb ? find_account_name(nb) : -1;
		if(a < 0 || b < 0)
			return admin_fail(out, "no such account");
		if(a == b)
			return admin_fail(out, "same account");
		int fr = find_friendship(a, b);
		if(cmd[0] == 'f' && fr < 0) {
			if(!grow((void**)&friendships, &friendship_count, &friendship_cap,
					 sizeof(*friendships)))
				return admin_fail(out, "out of memory");
			friendships[friendship_count++] = (struct pair) {a, b};
		} else if(cmd[0] == 'u' && fr >= 0) {
			friendships[fr] = friendships[--friendship_count];
		}
		data_save();
		notify_account(a);
		notify_account(b);
		lobby_log("admin: %s '%s' '%s'", cmd, accounts[a].name,
				  accounts[b].name);
		admin_ok(out);
		return true;
	}

	if(!strcmp(cmd, "link")) {
		char* code = next_token(&s);
		char* an = next_token(&s);
		int acc = an ? find_account_name(an) : -1;
		if(acc < 0)
			return admin_fail(out, "no such account");
		expire_codes(now_ms());
		int ci = code ? find_code(code) : -1;
		if(ci < 0)
			return admin_fail(out, "unknown code");
		struct device* d = devices + codes[ci].device;
		if(!device_has_account(d, acc)) {
			if(d->account_count >= LOBBY_MAX_ACCOUNTS)
				return admin_fail(out, "too many accounts on this console");
			d->accounts[d->account_count++] = acc;
			data_save();
		}
		codes[ci] = codes[--code_count];
		struct lconn* lc = control_of_device((int)(d - devices));
		if(lc) {
			push_accounts(lc);
			char msg[64];
			snprintf(msg, sizeof(msg), "Account %s linked", accounts[acc].name);
			send_text(lc, LMSG_NOTICE, msg);
		}
		lobby_log("admin: device %s linked to '%s'", d->id, accounts[acc].name);
		admin_ok(out);
		json_object_set_string(out, "console", d->id);
		return true;
	}

	if(!strcmp(cmd, "unlink")) {
		char* an = next_token(&s);
		char* did = next_token(&s);
		int acc = an ? find_account_name(an) : -1;
		int dev = did ? find_device(did) : -1;
		if(acc < 0)
			return admin_fail(out, "no such account");
		if(dev < 0 || !device_has_account(devices + dev, acc))
			return admin_fail(out, "console not linked");
		device_unlink(dev, acc);
		admin_ok(out);
		return true;
	}

	if(!strcmp(cmd, "players")) {
		char* an = next_token(&s);
		int acc = an ? find_account_name(an) : -1;
		if(acc < 0)
			return admin_fail(out, "no such account");
		admin_ok(out);
		json_object_set_string(out, "account", accounts[acc].name);
		json_object_set_value(out, "players", account_players_json(acc));
		return true;
	}

	if(!strcmp(cmd, "friends")) {
		char* an = next_token(&s);
		int acc = an ? find_account_name(an) : -1;
		if(acc < 0)
			return admin_fail(out, "no such account");
		JSON_Value* list = json_value_init_array();
		for(int b = 0; b < account_count; b++) {
			if(b == acc || !accounts_friends(acc, b))
				continue;
			JSON_Value* e = json_value_init_object();
			json_object_set_string(json_object(e), "account", accounts[b].name);
			json_object_set_value(json_object(e), "players",
								  account_players_json(b));
			json_array_append_value(json_array(list), e);
		}
		admin_ok(out);
		json_object_set_string(out, "account", accounts[acc].name);
		json_object_set_value(out, "friends", list);
		return true;
	}

	if(!strcmp(cmd, "consoles")) {
		char* an = next_token(&s);
		int acc = an ? find_account_name(an) : -1;
		if(acc < 0)
			return admin_fail(out, "no such account");
		JSON_Value* list = json_value_init_array();
		for(int d = 0; d < device_count; d++) {
			if(!device_has_account(devices + d, acc))
				continue;
			struct lconn* lc = control_of_device(d);
			JSON_Value* e = json_value_init_object();
			json_object_set_string(json_object(e), "id", devices[d].id);
			json_object_set_boolean(json_object(e), "online", lc != NULL);
			/* unix time; while online the login time */
			json_object_set_number(json_object(e), "last_seen",
								   (double)devices[d].last_seen);
			/* who of this account plays there right now */
			JSON_Value* act = json_value_init_array();
			for(int k = 0; lc && k < lc->active_count; k++)
				if(players[lc->active[k]].account == acc)
					json_array_append_string(json_array(act),
											 players[lc->active[k]].name);
			json_object_set_value(json_object(e), "playing", act);
			json_array_append_value(json_array(list), e);
		}
		admin_ok(out);
		json_object_set_string(out, "account", accounts[acc].name);
		json_object_set_value(out, "consoles", list);
		return true;
	}

	if(!strcmp(cmd, "accounts")) {
		JSON_Value* list = json_value_init_array();
		for(int a = 0; a < account_count; a++)
			json_array_append_string(json_array(list), accounts[a].name);
		admin_ok(out);
		json_object_set_value(out, "accounts", list);
		return true;
	}

	return admin_fail(out, "unknown command");
}

/* ------------------------------------------------------------ admin port */

struct admin_client {
	int fd;
	char in[ADMIN_LINE_MAX];
	size_t in_len;
	bool overlong; /* skipping the rest of a too long line */
	char* out;
	size_t out_len, out_pos;
	uint32_t last_ms;
	bool peer_closed;
};

static int admin_lfd = -1;
static struct admin_client admins[ADMIN_MAX_CLIENTS];
static int admin_count;

/* TCP server socket on the loopback interface only */
static int admin_listen(uint16_t port) {
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if(fd < 0)
		return -1;
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int flags = fcntl(fd, F_GETFL, 0);
	if(bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0
	   || flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static void admin_reply(struct admin_client* ac, JSON_Value* v) {
	char* text = json_serialize_to_string(v);
	if(!text)
		return;
	size_t n = strlen(text);
	char* grown = realloc(ac->out, ac->out_len + n + 1);
	if(grown) {
		ac->out = grown;
		memcpy(ac->out + ac->out_len, text, n);
		ac->out[ac->out_len + n] = '\n';
		ac->out_len += n + 1;
	}
	json_free_serialized_string(text);
}

static void admin_line(struct admin_client* ac, char* line) {
	size_t n = strlen(line);
	if(n > 0 && line[n - 1] == '\r')
		line[n - 1] = 0;
	JSON_Value* v = json_value_init_object();
	admin_command(line, json_object(v));
	admin_reply(ac, v);
	json_value_free(v);
}

static void admin_read(struct admin_client* ac) {
	char buf[ADMIN_LINE_MAX];
	int n;
	while((n = nsock_recv(ac->fd, buf, sizeof(buf))) > 0) {
		for(int i = 0; i < n; i++) {
			char ch = buf[i];
			if(ch == '\n') {
				if(ac->overlong) {
					JSON_Value* v = json_value_init_object();
					admin_fail(json_object(v), "line too long");
					admin_reply(ac, v);
					json_value_free(v);
				} else {
					ac->in[ac->in_len] = 0;
					admin_line(ac, ac->in);
				}
				ac->in_len = 0;
				ac->overlong = false;
			} else if(ac->in_len + 1 < sizeof(ac->in)) {
				ac->in[ac->in_len++] = ch;
			} else {
				ac->overlong = true;
			}
		}
	}
	if(n == NSOCK_CLOSED)
		ac->peer_closed = true;
}

static void admin_drop(int i) {
	nsock_close(admins[i].fd);
	free(admins[i].out);
	admins[i] = admins[--admin_count];
}

static void admin_update(uint32_t now) {
	if(admin_lfd < 0)
		return;
	int fd;
	while((fd = accept(admin_lfd, NULL, NULL)) >= 0) {
		int flags = fcntl(fd, F_GETFL, 0);
		if(admin_count >= ADMIN_MAX_CLIENTS || flags < 0
		   || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
			close(fd);
			continue;
		}
		struct admin_client* ac = admins + admin_count++;
		memset(ac, 0, sizeof(*ac));
		ac->fd = fd;
		ac->last_ms = now;
	}

	for(int i = 0; i < admin_count; i++) {
		struct admin_client* ac = admins + i;
		size_t before = ac->out_len;
		if(!ac->peer_closed)
			admin_read(ac);
		if(ac->out_len != before)
			ac->last_ms = now;
		bool failed = false;
		while(ac->out_pos < ac->out_len) {
			int sent = nsock_send(ac->fd, ac->out + ac->out_pos,
								  ac->out_len - ac->out_pos);
			if(sent == NSOCK_CLOSED)
				failed = true;
			if(sent <= 0)
				break;
			ac->out_pos += (size_t)sent;
		}
		if(ac->out_pos == ac->out_len)
			ac->out_pos = ac->out_len = 0;
		/* answered everything the client asked before it hung up */
		bool done = ac->peer_closed && ac->out_len == 0;
		if(failed || done || now - ac->last_ms > ADMIN_IDLE_MS)
			admin_drop(i--);
	}
}

static void admin_close_all(void) {
	while(admin_count > 0)
		admin_drop(admin_count - 1);
	if(admin_lfd >= 0)
		close(admin_lfd);
	admin_lfd = -1;
}

/* ------------------------------------------------------------------ loop */

static void drop_conn(int index) {
	struct lconn* lc = conns[index];
	if(lc->kind == CONN_CONTROL) {
		lc->kind = CONN_NEW; /* no longer counts as online */
		devices[lc->device].last_seen = (int64_t)time(NULL);
		data_save();
		lobby_log("device %s offline", devices[lc->device].id);
		notify_conn_players(lc);
	}
	if(lc->kind == CONN_RELAY && lc->relay_ms) {
		uint32_t ms = now_ms() - lc->relay_ms;
		lobby_log("relay session %08x: %s sent %llu KB in %u s (%llu KB/s)",
				  lc->session, lc->relay_host ? "host" : "client",
				  (unsigned long long)(lc->relayed / 1024), ms / 1000,
				  (unsigned long long)(ms ? lc->relayed / ms * 1000 / 1024 : 0));
	}
	const char* tls_error = net_conn_tls_error(&lc->c);
	if(tls_error[0] && !net_tls_plaintext(lc->c.tls))
		lobby_log("%s: %s", lc->addr, tls_error);
	else if(lc->c.tls && !net_tls_ready(lc->c.tls))
		lobby_log("%s: gone before the TLS handshake finished (%u ms)",
				  lc->addr, now_ms() - lc->created_ms);
	else if(!lc->tls_decided)
		lobby_log("%s: gone before sending anything (%u ms)", lc->addr,
				  now_ms() - lc->created_ms);
	if(lc->peer) {
		/* the other end of the relay goes too, after what it still has to
		 * send (the last words of this end, forwarded just now) */
		lc->peer->peer = NULL;
		lc->peer->closing = true;
		lc->peer->closing_ms = now_ms();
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

void lobby_reload_certificate(void) {
	reload_requested = 1;
}

static void check_certificate(bool force) {
	if(net_tls_server_reload(tls_server, force))
		lobby_log("certificate loaded from %s", config->cert_file);
	else if(force)
		lobby_log("certificate not reloaded: %s", net_tls_last_error());
}

int lobby_run(const struct lobby_config* cfg, volatile sig_atomic_t* stop) {
	config = cfg;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	t0_sec = (uint32_t)ts.tv_sec;
	srand((unsigned)time(NULL));

	device_count = account_count = player_count = friendship_count = 0;
	tombstone_count = 0;
	code_count = conn_count = session_count = 0;
	if(!net_tls_init()) {
		fprintf(stderr, "lobby: TLS unusable: %s\n", net_tls_last_error());
		return 1;
	}
	char tls_err[128];
	tls_server = net_tls_server_load(cfg->cert_file ? cfg->cert_file : "",
									 cfg->key_file ? cfg->key_file : "",
									 tls_err, sizeof(tls_err));
	if(!tls_server) {
		fprintf(stderr, "lobby: no certificate (%s, %s): %s\n",
				cfg->cert_file ? cfg->cert_file : "-",
				cfg->key_file ? cfg->key_file : "-", tls_err);
		return 1;
	}
	reload_requested = 0;
	uint32_t cert_checked = now_ms();

	data_load();

	int lfd = nsock_listen(cfg->port);
	if(lfd < 0) {
		fprintf(stderr, "lobby: cannot listen on port %u: %s\n", cfg->port,
				nsock_last_error());
		net_tls_server_free(tls_server);
		tls_server = NULL;
		return 1;
	}
	lobby_log("listening on port %u", cfg->port);

	int* fds = NULL;
	bool* ww = NULL;
	int fds_cap = 0;
	admin_count = 0;
	admin_lfd = -1;
	if(cfg->admin_port) {
		admin_lfd = admin_listen(cfg->admin_port);
		if(admin_lfd < 0) {
			fprintf(stderr, "lobby: cannot open admin port %u\n",
					cfg->admin_port);
			nsock_close(lfd);
			net_tls_server_free(tls_server);
			tls_server = NULL;
			return 1;
		}
		lobby_log("admin port %u on 127.0.0.1", cfg->admin_port);
	}

	while(!*stop) {
		uint32_t now = now_ms();

		if(reload_requested) {
			reload_requested = 0;
			check_certificate(true);
			cert_checked = now;
		} else if(now - cert_checked >= CERT_CHECK_MS) {
			check_certificate(false);
			cert_checked = now;
		}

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

		admin_update(now);

		for(int i = 0; i < conn_count; i++) {
			struct lconn* lc = conns[i];
			bool alive = !lc->dead;
			if(alive && !lc->tls_decided)
				alive = decide_tls(lc);
			if(alive && lc->tls_decided)
				alive = net_conn_pump(&lc->c, now);
			if(alive && !lc->tls_logged && net_tls_ready(lc->c.tls)) {
				/* on a LAN this is mostly the device's computing time */
				lc->tls_logged = true;
				lobby_log("%s: TLS handshake %u ms", lc->addr,
						  now - lc->created_ms);
			}
			if(alive)
				alive = handle_frames(lc);
			if(alive && lc->kind == CONN_NEW
			   && now - lc->created_ms > LOGIN_TIMEOUT_MS)
				alive = false;
			if(alive && lc->closing
			   && (net_conn_pending(&lc->c) == 0
				   || (int32_t)(now - lc->closing_ms) > (int32_t)RELAY_CLOSE_MS))
				alive = false;
			if(!alive)
				lc->dead = true;
		}
		/* forward after all reads (also what a dying end received last),
		 * then drop the dead; their peers close after flushing */
		for(int i = 0; i < conn_count; i++)
			if(conns[i]->kind == CONN_RELAY)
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

		int n = conn_count + admin_count + 2;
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
			if(admin_lfd >= 0) {
				fds[k] = admin_lfd;
				ww[k++] = false;
			}
			for(int i = 0; i < admin_count; i++) {
				fds[k] = admins[i].fd;
				ww[k++] = admins[i].out_len > 0;
			}
			for(int i = 0; i < conn_count; i++) {
				fds[k] = conns[i]->c.fd;
				ww[k++] = net_conn_wait_write(&conns[i]->c);
			}
			nsock_wait(fds, ww, k, 10);
		}
	}

	while(conn_count > 0)
		drop_conn(conn_count - 1);
	admin_close_all();
	free(fds);
	free(ww);
	nsock_close(lfd);
	net_tls_server_free(tls_server);
	tls_server = NULL;
	data_save();
	free(devices);
	free(accounts);
	free(players);
	free(friendships);
	free(tombstones);
	free(codes);
	free(conns);
	free(sessions);
	devices = NULL;
	accounts = NULL;
	players = NULL;
	friendships = NULL;
	tombstones = NULL;
	codes = NULL;
	conns = NULL;
	sessions = NULL;
	device_cap = account_cap = player_cap = friendship_cap = 0;
	tombstone_cap = 0;
	code_cap = conn_cap = session_cap = 0;
	lobby_log("stopped");
	return 0;
}
