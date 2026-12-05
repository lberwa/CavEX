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

/* Lobby service test: accounts and players made through the admin port
 * (JSON answers), two devices link accounts by code, activate players, see
 * each other online and hosting (also through the admin port), join
 * through the relay (data both ways), a stranger is refused, rename and
 * delete of players, unlink, wrong secret, and a restart (persistence).
 * Everything goes over TLS with a test CA; an old game in plain text is
 * told to update. */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../network/lobby_proto.h"
#include "../network/net_conn.h"
#include "../network/net_socket.h"
#include "../network/net_tls.h"
#include "../network/protocol.h"
#include "../parson/parson.h"
#include "../network/test_certs.h"
#include "lobby_server.h"

#define PORT 25591
#define ADMIN_PORT 25592
#define DATA "test_lobby.json"
#define CA_FILE "test_lobby_ca.pem"
#define CERT_FILE "test_lobby_cert.pem"
#define KEY_FILE "test_lobby_key.pem"

static int failures = 0, checks = 0;
#define CHECK(cond, ...)                                                       \
	do {                                                                       \
		checks++;                                                              \
		if(!(cond)) {                                                          \
			failures++;                                                        \
			printf("FAIL %s:%d: ", __FILE__, __LINE__);                        \
			printf(__VA_ARGS__);                                               \
			printf("\n");                                                      \
		}                                                                      \
	} while(0)

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

/* ------------------------------------------------------------ the lobby */

static volatile sig_atomic_t lobby_stop = 0;
static pthread_t lobby_thread;

static void* lobby_main(void* arg) {
	(void)arg;
	/* LOBBY_VERBOSE=1 shows the lobby's log */
	struct lobby_config cfg = {.port = PORT,
							   .data_file = DATA,
							   .quiet = !getenv("LOBBY_VERBOSE"),
							   .admin_port = ADMIN_PORT,
							   .cert_file = CERT_FILE,
							   .key_file = KEY_FILE};
	lobby_run(&cfg, &lobby_stop);
	return NULL;
}

static void lobby_start(void) {
	lobby_stop = 0;
	pthread_create(&lobby_thread, NULL, lobby_main, NULL);
	usleep(100 * 1000);
}

static void lobby_shutdown(void) {
	lobby_stop = 1;
	pthread_join(lobby_thread, NULL);
}

/* one admin command over a fresh connection, like the web site does it;
 * the answer stays valid until the next call */
static JSON_Value* admin_answer;

static JSON_Object* admin(const char* line) {
	json_value_free(admin_answer);
	admin_answer = NULL;
	char reply[16384];
	size_t got = 0;
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in addr;
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_port = htons(ADMIN_PORT);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	struct timeval tv = {.tv_sec = 2};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	if(fd >= 0 && !connect(fd, (struct sockaddr*)&addr, sizeof(addr))) {
		char buf[256];
		int n = snprintf(buf, sizeof(buf), "%s\n", line);
		if(send(fd, buf, (size_t)n, 0) == n) {
			while(got + 1 < sizeof(reply) && !memchr(reply, '\n', got)) {
				ssize_t r = recv(fd, reply + got, sizeof(reply) - 1 - got, 0);
				if(r <= 0)
					break;
				got += (size_t)r;
			}
		}
	}
	if(fd >= 0)
		close(fd);
	reply[got] = 0;
	admin_answer = json_parse_string(reply);
	if(!admin_answer) {
		printf("admin '%s': no JSON answer ('%s')\n", line, reply);
		admin_answer = json_value_init_object();
	}
	return json_object(admin_answer);
}

static bool admin_ok(const char* line) {
	return json_object_get_boolean(admin(line), "ok") == 1;
}

static const char* admin_error(const char* line) {
	const char* e = json_object_get_string(admin(line), "error");
	return e ? e : "";
}

/* ----------------------------------------------------------- a device */

struct device {
	struct net_conn c;
	const char* id;
	const char* secret;
	struct lobby_accounts accounts;
	bool got_accounts;
	char friends_for[LOBBY_ID_LEN + 1];
	struct lobby_list friends; /* last FRIENDS push */
	char code[LOBBY_CODE_LEN + 1];
	char last_notice[96];
	char join_fail[96];
	uint32_t session;
	bool got_session, got_relay_open, login_ok, login_fail;
	char login_fail_text[96];
	/* order of arrival: frame counter when the last result / account list
	 * came in */
	int frames, result_frame, accounts_frame;
	/* last PLAYER_RESULT */
	uint8_t result_req, result;
	char result_id[LOBBY_ID_LEN + 1];
	bool got_result;
	/* last DELETED_RESULT */
	struct lobby_deleted deleted[64];
	int deleted_count;
	bool got_deleted;
};

static bool dev_open(struct device* k, const char* id, const char* secret) {
	memset(k, 0, sizeof(*k));
	k->id = id;
	k->secret = secret;
	int fd = nsock_connect("127.0.0.1", PORT);
	if(fd < 0)
		return false;
	net_conn_init(&k->c, fd, now_ms());
	k->c.tls = net_tls_client(fd, "localhost");
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_LOGIN);
	lobby_write_login(&k->c.out, id, secret);
	net_conn_end(&k->c, f);
	return true;
}

/* pump and process frames for up to ms milliseconds */
static void dev_run(struct device* k, uint32_t ms) {
	uint32_t start = now_ms();
	do {
		/* frames received together with the close are still processed */
		bool alive = net_conn_pump(&k->c, now_ms());
		uint8_t type;
		struct wire_reader r;
		while(net_conn_peek(&k->c, &type, &r) == 1) {
			k->frames++;
			if(type == LMSG_PLAYER_RESULT)
				k->result_frame = k->frames;
			if(type == LMSG_ACCOUNTS)
				k->accounts_frame = k->frames;
			switch(type) {
				case LMSG_LOGIN_OK: k->login_ok = true; break;
				case LMSG_LOGIN_FAIL:
					k->login_fail = true;
					lobby_read_text(&r, k->login_fail_text,
									sizeof(k->login_fail_text));
					break;
				case LMSG_ACCOUNTS:
					k->got_accounts = lobby_read_accounts(&r, &k->accounts);
					break;
				case LMSG_LINK_CODE: {
					uint16_t s;
					lobby_read_link_code(&r, k->code, sizeof(k->code), &s);
				} break;
				case LMSG_FRIENDS:
					lobby_read_friends(&r, k->friends_for, &k->friends);
					break;
				case LMSG_NOTICE:
					lobby_read_text(&r, k->last_notice, sizeof(k->last_notice));
					break;
				case LMSG_PLAYER_RESULT:
					k->got_result = lobby_read_player_result(
						&r, &k->result_req, k->result_id, &k->result);
					break;
				case LMSG_DELETED_RESULT:
					k->got_deleted = lobby_read_deleted(&r, &k->deleted_count,
														k->deleted, 64);
					break;
				case LMSG_JOIN_FAIL:
					lobby_read_text(&r, k->join_fail, sizeof(k->join_fail));
					break;
				case LMSG_JOIN_SESSION: {
					char n[32];
					k->got_session = lobby_read_session(&r, &k->session, n,
														sizeof(n));
				} break;
				case LMSG_RELAY_OPEN: {
					char n[32];
					k->got_relay_open = lobby_read_session(&r, &k->session, n,
														   sizeof(n));
				} break;
				case PMSG_PING: {
					uint32_t t = wire_get_u32(&r);
					size_t f = net_conn_begin(&k->c, PMSG_PONG);
					wire_u32(&k->c.out, t);
					net_conn_end(&k->c, f);
				} break;
				default: break;
			}
			net_conn_pop(&k->c);
		}
		if(!alive)
			return;
		usleep(2000);
	} while(now_ms() - start < ms);
}

static void dev_empty(struct device* k, enum lobby_msg type) {
	size_t f = net_conn_begin(&k->c, (enum proto_msg)type);
	net_conn_end(&k->c, f);
}

static void dev_activate(struct device* k, int count,
						 const char ids[][LOBBY_ID_LEN + 1]) {
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_ACTIVATE);
	lobby_write_activate(&k->c.out, count, ids);
	net_conn_end(&k->c, f);
}

/* account player actions; the answer lands in k->result */
static void dev_player_create(struct device* k, const char* account,
							  const char* id, const char* name) {
	k->got_result = false;
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_PLAYER_CREATE);
	lobby_write_player_create(&k->c.out, account, id, name);
	net_conn_end(&k->c, f);
	dev_run(k, 150);
}

static void dev_player_rename(struct device* k, const char* id,
							  const char* name) {
	k->got_result = false;
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_PLAYER_RENAME);
	lobby_write_player_rename(&k->c.out, id, name);
	net_conn_end(&k->c, f);
	dev_run(k, 150);
}

/* LMSG_PLAYER_DECOUPLE or LMSG_PLAYER_DELETE */
static void dev_player_id_cmd(struct device* k, enum lobby_msg type,
							  const char* id) {
	k->got_result = false;
	size_t f = net_conn_begin(&k->c, (enum proto_msg)type);
	lobby_write_id(&k->c.out, id);
	net_conn_end(&k->c, f);
	dev_run(k, 150);
}

static bool result_is(const struct device* k, enum lobby_msg req,
					  enum lobby_player_result want) {
	return k->got_result && k->result_req == req && k->result == want;
}

/* ask which of these player ids were deleted; answer in k->deleted */
static void dev_deleted_query(struct device* k, int count,
							  const char ids[][LOBBY_ID_LEN + 1]) {
	k->got_deleted = false;
	k->deleted_count = 0;
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_DELETED_QUERY);
	lobby_write_ids(&k->c.out, count, ids);
	net_conn_end(&k->c, f);
	dev_run(k, 150);
}

/* join with the players of the local slots (players[0] asks) */
static void dev_join(struct device* k, int count,
					 const char players[][LOBBY_ID_LEN + 1],
					 const char* host) {
	k->join_fail[0] = 0;
	k->got_session = false;
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_JOIN);
	lobby_write_join(&k->c.out, count, players, host);
	net_conn_end(&k->c, f);
}

/* link this device to an account through a fresh code */
static void dev_link(struct device* k, const char* account) {
	k->code[0] = 0;
	dev_empty(k, LMSG_LINK_START);
	dev_run(k, 100);
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "link %s %s", k->code, account);
	JSON_Object* o = admin(cmd);
	const char* console = json_object_get_string(o, "console");
	CHECK(json_object_get_boolean(o, "ok") == 1 && console
			  && !strcmp(console, k->id),
		  "link %s answered", account);
	dev_run(k, 100);
}

static const struct lobby_profile* profile_named(const struct device* k,
												  const char* name) {
	for(int a = 0; a < k->accounts.count; a++)
		for(int p = 0; p < k->accounts.entries[a].player_count; p++)
			if(!strcmp(k->accounts.entries[a].players[p].name, name))
				return &k->accounts.entries[a].players[p];
	return NULL;
}

static const struct lobby_player* friend_named(const struct device* k,
											   const char* name) {
	for(int i = 0; i < k->friends.count; i++)
		if(!strcmp(k->friends.entries[i].name, name))
			return k->friends.entries + i;
	return NULL;
}

/* raw relay end */
static bool relay_open(struct net_conn* c, uint32_t session,
					   enum lobby_role role, const char* id,
					   const char* secret) {
	int fd = nsock_connect("127.0.0.1", PORT);
	if(fd < 0)
		return false;
	net_conn_init(c, fd, now_ms());
	c->tls = net_tls_client(fd, "localhost");
	c->keepalive = false; /* raw stream: no PING frames from us */
	size_t f = net_conn_begin(c, (enum proto_msg)LMSG_RELAY_ATTACH);
	lobby_write_attach(&c->out, session, role, id, secret);
	net_conn_end(c, f);
	return true;
}

static void write_file(const char* path, const char* text) {
	FILE* f = fopen(path, "wb");
	if(f) {
		fputs(text, f);
		fclose(f);
	}
}

static size_t relay_collect(struct net_conn* c, uint8_t* out, size_t want,
							uint32_t ms) {
	size_t got = 0;
	uint32_t start = now_ms();
	while(got < want && now_ms() - start < ms) {
		if(!net_conn_pump(c, now_ms()))
			break;
		size_t avail = c->in.len - c->in_pos;
		if(avail > want - got)
			avail = want - got;
		memcpy(out + got, c->in.data + c->in_pos, avail);
		c->in_pos += avail;
		got += avail;
		usleep(1000);
	}
	return got;
}

int main(void) {
	const char* idA = "aaaaaaaaaaaaaaaa";
	const char* secA = "0123456789abcdef0123456789abcdef";
	const char* idB = "bbbbbbbbbbbbbbbb";
	const char* secB = "fedcba9876543210fedcba9876543210";
	const char* idC = "cccccccccccccccc";
	const char* secC = "00112233445566778899aabbccddeeff";
	remove(DATA);
	write_file(CA_FILE, test_ca);
	write_file(CERT_FILE, test_srv);
	write_file(KEY_FILE, test_srv_key);
	setenv("CAVEX_LOBBY_CA", CA_FILE, 1);
	CHECK(net_tls_init(), "TLS init: %s", net_tls_last_error());
	lobby_start();

	{
		/* an old game talks plain text: it is told to update */
		struct device O;
		CHECK(dev_open(&O, idC, secC), "plain connect");
		net_tls_free(O.c.tls);
		O.c.tls = NULL;
		dev_run(&O, 500);
		CHECK(O.login_fail && !strcmp(O.login_fail_text, "Please update CavEX"),
			  "plain text game told to update ('%s')", O.login_fail_text);
		net_conn_close(&O.c);
	}

	/* the site creates accounts, players and a friendship */
	JSON_Object* o = admin("account alice");
	const char* acc_id = json_object_get_string(o, "id");
	CHECK(json_object_get_boolean(o, "ok") == 1 && acc_id
			  && strlen(acc_id) == LOBBY_ID_LEN,
		  "account created with id");
	CHECK(admin_ok("account bob") && admin_ok("account carol"), "accounts");
	CHECK(!strcmp(admin_error("account ALICE"), "account exists"),
		  "account names are unique (any case)");
	CHECK(!strcmp(admin_error("account bad/name"), "bad account name"),
		  "bad account name refused");
	CHECK(admin_ok("player alice Alice") && admin_ok("player alice Alicia")
			  && admin_ok("player bob Bob") && admin_ok("player carol Carl"),
		  "players");
	CHECK(!strcmp(admin_error("player alice alice"), "name taken"),
		  "player name unique within the account (any case)");
	{
		/* the same name in another account is fine */
		JSON_Object* o2 = admin("player carol Alice");
		char other[LOBBY_ID_LEN + 1] = "";
		const char* oid = json_object_get_string(o2, "id");
		if(oid)
			snprintf(other, sizeof(other), "%s", oid);
		CHECK(other[0], "same name in another account");
		char del[64];
		snprintf(del, sizeof(del), "delete %s", other);
		CHECK(admin_ok(del), "and gone again");
	}
	CHECK(!strcmp(admin_error("player nobody X"), "no such account"),
		  "player of an unknown account refused");
	CHECK(!strcmp(admin_error("player carol 12345678901234567"),
				  "bad player name"),
		  "too long player name refused");
	CHECK(admin_ok("friend alice bob"), "friendship");
	CHECK(!strcmp(admin_error("frobnicate"), "unknown command"),
		  "unknown command");
	o = admin("accounts");
	CHECK(json_array_get_count(json_object_get_array(o, "accounts")) == 3,
		  "three accounts listed");

	static struct device A, B, C;
	CHECK(dev_open(&A, idA, secA) && dev_open(&B, idB, secB)
			  && dev_open(&C, idC, secC),
		  "connect");
	dev_run(&A, 150);
	dev_run(&B, 150);
	dev_run(&C, 150);
	CHECK(A.login_ok && B.login_ok && C.login_ok, "login (%d %d %d: %s%s%s)",
		  A.login_ok, B.login_ok, C.login_ok, net_conn_tls_error(&A.c),
		  net_conn_tls_error(&B.c), net_conn_tls_error(&C.c));
	CHECK(A.got_accounts && A.accounts.count == 0, "no accounts yet");

	/* linking by code */
	dev_link(&A, "alice");
	CHECK(strlen(A.code) == LOBBY_CODE_LEN && A.code[3] == '-', "code '%s'",
		  A.code);
	CHECK(A.accounts.count == 1 && A.accounts.entries[0].player_count == 2
			  && !strcmp(A.accounts.entries[0].name, "alice"),
		  "alice linked (%d accounts)", A.accounts.count);
	CHECK(!strcmp(A.last_notice, "Account alice linked"), "notice '%s'",
		  A.last_notice);
	dev_link(&B, "bob");
	dev_link(&C, "carol");
	CHECK(B.accounts.count == 1 && C.accounts.count == 1, "bob, carol linked");

	const struct lobby_profile* alice = profile_named(&A, "Alice");
	const struct lobby_profile* bob = profile_named(&B, "Bob");
	const struct lobby_profile* carl = profile_named(&C, "Carl");
	CHECK(alice && bob && carl, "profiles");
	if(!alice || !bob || !carl)
		return 1;
	char a_id[1][LOBBY_ID_LEN + 1], b_id[1][LOBBY_ID_LEN + 1],
		c_id[1][LOBBY_ID_LEN + 1];
	snprintf(a_id[0], sizeof(a_id[0]), "%s", alice->id);
	snprintf(b_id[0], sizeof(b_id[0]), "%s", bob->id);
	snprintf(c_id[0], sizeof(c_id[0]), "%s", carl->id);

	/* activation: presence */
	dev_activate(&A, 1, (const char(*)[LOBBY_ID_LEN + 1])a_id);
	dev_activate(&B, 1, (const char(*)[LOBBY_ID_LEN + 1])b_id);
	dev_activate(&C, 1, (const char(*)[LOBBY_ID_LEN + 1])c_id);
	dev_run(&B, 100);
	dev_run(&C, 100);
	dev_run(&A, 150);
	const struct lobby_player* fb = friend_named(&A, "Bob");
	const struct lobby_player* fa2 = friend_named(&A, "Alicia");
	CHECK(!strcmp(A.friends_for, alice->id) && fb && fb->online
			  && !strcmp(fb->account, "bob") && fa2 && !fa2->online
			  && !friend_named(&A, "Carl"),
		  "Alice sees Bob online, Alicia offline, not Carl (%d)",
		  A.friends.count);

	/* hosting */
	size_t f = net_conn_begin(&B.c, (enum proto_msg)LMSG_HOST_START);
	lobby_write_host_start(&B.c.out, bob->id, "Bob World", 1, PROTO_VERSION);
	net_conn_end(&B.c, f);
	dev_run(&B, 100);
	dev_run(&A, 150);
	fb = friend_named(&A, "Bob");
	CHECK(fb && fb->hosting && !strcmp(fb->world, "Bob World")
			  && fb->game_version == PROTO_VERSION,
		  "Alice sees Bob hosting");

	/* the web site's view of the same */
	o = admin("friends alice");
	JSON_Array* fl = json_object_get_array(o, "friends");
	JSON_Object* fbob = json_array_get_object(fl, 0);
	JSON_Object* pbob
		= json_array_get_object(json_object_get_array(fbob, "players"), 0);
	CHECK(json_array_get_count(fl) == 1
			  && !strcmp(json_object_get_string(fbob, "account"), "bob")
			  && pbob && json_object_get_boolean(pbob, "online") == 1
			  && json_object_get_string(pbob, "hosting")
			  && !strcmp(json_object_get_string(pbob, "hosting"), "Bob World"),
		  "admin: alice's friends = bob, Bob hosting");
	o = admin("players alice");
	JSON_Array* pl = json_object_get_array(o, "players");
	CHECK(json_array_get_count(pl) == 2
			  && json_object_get_boolean(json_array_get_object(pl, 0), "online")
				  == 1
			  && json_object_get_boolean(json_array_get_object(pl, 1), "online")
				  == 0
			  && json_object_get_value(json_array_get_object(pl, 1), "hosting")
			  && json_value_get_type(json_object_get_value(
					 json_array_get_object(pl, 1), "hosting"))
				  == JSONNull,
		  "admin: Alice online, Alicia offline");
	o = admin("consoles alice");
	JSON_Object* con
		= json_array_get_object(json_object_get_array(o, "consoles"), 0);
	CHECK(con && !strcmp(json_object_get_string(con, "id"), idA)
			  && json_object_get_boolean(con, "online") == 1
			  && json_array_get_count(json_object_get_array(con, "playing")) == 1,
		  "admin: alice's console online with one player");
	CHECK(con && json_object_get_number(con, "last_seen") > 1700000000,
		  "admin: console has a last_seen time");
	CHECK(!strcmp(admin_error("friends nobody"), "no such account"),
		  "admin: unknown account");

	/* consoles manage the players of their accounts; H is a second console
	 * of alice that must see every change */
	{
		static struct device H;
		dev_open(&H, "1313131313131313", "0123456789abcdef0123456789abcdef");
		dev_run(&H, 150);
		dev_link(&H, "alice");
		char alice_acc[LOBBY_ID_LEN + 1], carol_acc[LOBBY_ID_LEN + 1];
		snprintf(alice_acc, sizeof(alice_acc), "%s", A.accounts.entries[0].id);
		snprintf(carol_acc, sizeof(carol_acc), "%s", C.accounts.entries[0].id);
		const char* new_id = "0123456789abcdef";

		dev_player_create(&A, alice_acc, new_id, "New Guy");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_OK)
				  && !strcmp(A.result_id, new_id),
			  "create with the console's id");
		dev_run(&H, 150);
		const struct lobby_profile* guy = profile_named(&H, "New Guy");
		CHECK(guy && !strcmp(guy->id, new_id),
			  "the other console sees the new player with that id");

		dev_player_create(&A, alice_acc, new_id, "Other");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_ID_TAKEN), "id taken");
		dev_player_create(&A, alice_acc, "not-an-id", "Other");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_ID_TAKEN),
			  "a malformed id counts as taken");
		dev_player_create(&A, alice_acc, "1111111111111111", "alice");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_NAME_TAKEN),
			  "name taken (any case)");
		dev_player_create(&A, carol_acc, "2222222222222222", "X");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_NOT_LINKED),
			  "only into accounts of this console");
		dev_player_create(&A, alice_acc, "3333333333333333",
						  "12345678901234567");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_BAD_NAME),
			  "17 characters are too long");
		dev_player_create(&A, alice_acc, "4444444444444444",
						  "Max Mustermann12");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_OK),
			  "16 characters with a space are fine");

		/* decouple: gone from the account, but not deleted */
		dev_player_id_cmd(&A, LMSG_PLAYER_DECOUPLE, new_id);
		CHECK(result_is(&A, LMSG_PLAYER_DECOUPLE, LPR_OK), "decouple");
		CHECK(A.result_frame < A.accounts_frame,
			  "the result comes before the new account list (%d, %d)",
			  A.result_frame, A.accounts_frame);
		dev_run(&H, 150);
		CHECK(!profile_named(&H, "New Guy"),
			  "the other console lost the decoupled player");
		char q[1][LOBBY_ID_LEN + 1];
		snprintf(q[0], sizeof(q[0]), "%s", new_id);
		dev_deleted_query(&A, 1, (const char(*)[LOBBY_ID_LEN + 1])q);
		CHECK(A.got_deleted && A.deleted_count == 0,
			  "decoupling leaves no tombstone");

		/* rename from the other console */
		dev_player_rename(&H, "4444444444444444", "Renamed");
		CHECK(result_is(&H, LMSG_PLAYER_RENAME, LPR_OK), "rename");
		dev_run(&A, 150);
		CHECK(profile_named(&A, "Renamed") != NULL,
			  "the first console sees the new name");
		dev_player_rename(&H, "4444444444444444", "ALICE");
		CHECK(result_is(&H, LMSG_PLAYER_RENAME, LPR_NAME_TAKEN),
			  "rename to a taken name");

		/* delete: tombstone, and the id cannot come back */
		dev_player_id_cmd(&A, LMSG_PLAYER_DELETE, "4444444444444444");
		CHECK(result_is(&A, LMSG_PLAYER_DELETE, LPR_OK), "delete");
		snprintf(q[0], sizeof(q[0]), "%s", "4444444444444444");
		dev_deleted_query(&A, 1, (const char(*)[LOBBY_ID_LEN + 1])q);
		CHECK(A.got_deleted && A.deleted_count == 1,
			  "deleting from a console leaves a tombstone");
		dev_player_create(&A, alice_acc, "4444444444444444", "Back");
		CHECK(result_is(&A, LMSG_PLAYER_CREATE, LPR_DELETED),
			  "a deleted id cannot come back");
		dev_player_id_cmd(&A, LMSG_PLAYER_DELETE, "5555555555555555");
		CHECK(result_is(&A, LMSG_PLAYER_DELETE, LPR_NO_SUCH_PLAYER),
			  "delete of an unknown player");
		net_conn_close(&H.c);
	}

	/* a stranger may not join */
	dev_join(&C, 1, (const char(*)[LOBBY_ID_LEN + 1])c_id, bob->id);
	dev_run(&C, 150);
	CHECK(!strcmp(C.join_fail, "Not a friend"), "stranger refused: '%s'",
		  C.join_fail);

	/* every player of a join must be an account player that is online on
	 * this console: Alicia is not activated yet */
	const struct lobby_profile* alicia = profile_named(&A, "Alicia");
	char pair[2][LOBBY_ID_LEN + 1];
	snprintf(pair[0], sizeof(pair[0]), "%s", alice->id);
	snprintf(pair[1], sizeof(pair[1]), "%s", alicia ? alicia->id : "");
	dev_join(&A, 2, (const char(*)[LOBBY_ID_LEN + 1])pair, bob->id);
	dev_run(&A, 150);
	CHECK(!strcmp(A.join_fail, "Only account players can play online"),
		  "join with a slot that is no account player: '%s'", A.join_fail);

	/* join through the relay, two account players at once */
	dev_activate(&A, 2, (const char(*)[LOBBY_ID_LEN + 1])pair);
	dev_run(&A, 100);
	dev_join(&A, 2, (const char(*)[LOBBY_ID_LEN + 1])pair, bob->id);
	dev_run(&A, 150);
	dev_run(&B, 150);
	CHECK(A.got_session && B.got_relay_open && A.session == B.session,
		  "relay session handed out");

	struct net_conn ra, rb;
	CHECK(relay_open(&ra, A.session, LOBBY_ROLE_CLIENT, idA, secA)
			  && relay_open(&rb, B.session, LOBBY_ROLE_HOST, idB, secB),
		  "relay connect");
	const char* hello = "hello through the relay";
	wire_bytes(&ra.out, hello, strlen(hello));
	uint8_t buf[64];
	/* the TLS handshake takes a few rounds: keep both ends going */
	size_t got = 0;
	uint32_t start = now_ms();
	while(got < strlen(hello) && now_ms() - start < 2000) {
		net_conn_pump(&ra, now_ms());
		got += relay_collect(&rb, buf + got, strlen(hello) - got, 10);
	}
	CHECK(got == strlen(hello) && !memcmp(buf, hello, got),
		  "client -> host bytes (%zu)", got);

	size_t big = 600 * 1024;
	uint8_t* data = malloc(big);
	uint8_t* recv_buf = malloc(big);
	for(size_t i = 0; i < big; i++)
		data[i] = (uint8_t)(i * 31 + 7);
	wire_bytes(&rb.out, data, big);
	got = 0;
	start = now_ms();
	while(got < big && now_ms() - start < 5000) {
		net_conn_pump(&rb, now_ms());
		got += relay_collect(&ra, recv_buf + got, big - got, 20);
	}
	CHECK(got == big && !memcmp(recv_buf, data, big),
		  "host -> client bulk %zu/%zu bytes", got, big);
	free(data);
	free(recv_buf);

	/* the host's last words (a REJECT, say) and its close arrive together:
	 * the words still reach the other end before it is closed too */
	const char* last_words = "the last words";
	wire_bytes(&rb.out, last_words, strlen(last_words));
	while(net_conn_pending(&rb) && net_conn_pump(&rb, now_ms()))
		;
	net_conn_close(&rb);
	char lw[32] = "";
	start = now_ms();
	bool closed = false;
	size_t lw_got = 0;
	while(!closed && now_ms() - start < 2000) {
		closed = !net_conn_pump(&ra, now_ms());
		size_t avail = ra.in.len - ra.in_pos;
		if(avail > sizeof(lw) - 1 - lw_got)
			avail = sizeof(lw) - 1 - lw_got;
		memcpy(lw + lw_got, ra.in.data + ra.in_pos, avail);
		ra.in_pos += avail;
		lw_got += avail;
		usleep(5000);
	}
	CHECK(lw_got == strlen(last_words) && !memcmp(lw, last_words, lw_got),
		  "data sent right before the close is forwarded ('%.*s')",
		  (int)lw_got, lw);
	CHECK(closed, "relay end closed with its peer");
	net_conn_close(&ra);

	/* wrong secret for an existing device */
	struct device X;
	dev_open(&X, idA, "00000000000000000000000000000000");
	dev_run(&X, 200);
	CHECK(X.login_fail && !X.login_ok, "wrong secret rejected");
	net_conn_close(&X.c);

	/* Bob goes offline -> Alice sees it */
	net_conn_close(&B.c);
	dev_run(&A, 200);
	fb = friend_named(&A, "Bob");
	CHECK(fb && !fb->online && !fb->hosting, "Bob offline");

	/* rename and delete reach the console at once */
	char cmd[96];
	snprintf(cmd, sizeof(cmd), "rename %s Carlos the 2nd", carl->id);
	CHECK(admin_ok(cmd), "rename");
	dev_run(&C, 150);
	CHECK(C.accounts.count == 1
			  && !strcmp(C.accounts.entries[0].players[0].name,
						 "Carlos the 2nd"),
		  "console sees the new name");
	char second_id[1][LOBBY_ID_LEN + 1] = {""};
	o = admin("player carol Second");
	if(json_object_get_string(o, "id"))
		snprintf(second_id[0], sizeof(second_id[0]), "%s",
				 json_object_get_string(o, "id"));
	CHECK(second_id[0][0], "second player for carol");
	char carol_id[LOBBY_ID_LEN + 1];
	snprintf(carol_id, sizeof(carol_id), "%s", C.accounts.entries[0].id);
	snprintf(cmd, sizeof(cmd), "rename %s SECOND", carl->id);
	CHECK(!strcmp(admin_error(cmd), "name taken"),
		  "rename to a name of the account refused");
	snprintf(cmd, sizeof(cmd), "rename %s carlos THE 2nd", carl->id);
	CHECK(admin_ok(cmd), "rename to its own name in other case");
	snprintf(cmd, sizeof(cmd), "delete %s", carl->id);
	CHECK(admin_ok(cmd), "delete");
	dev_run(&C, 150);
	CHECK(C.accounts.entries[0].player_count == 1
			  && !strcmp(C.accounts.entries[0].players[0].name, "Second"),
		  "console lost the deleted player");
	CHECK(!strcmp(admin_error(cmd), "no such player"), "deleted twice");

	/* a deleted player leaves a tombstone, an unknown id is just unknown */
	char query[2][LOBBY_ID_LEN + 1];
	snprintf(query[0], sizeof(query[0]), "%s", c_id[0]);
	snprintf(query[1], sizeof(query[1]), "%s", "0000000000000000");
	dev_deleted_query(&C, 2, (const char(*)[LOBBY_ID_LEN + 1])query);
	CHECK(C.got_deleted && C.deleted_count == 1
			  && !strcmp(C.deleted[0].id, c_id[0])
			  && !strcmp(C.deleted[0].account, carol_id),
		  "delete leaves a tombstone (%d)", C.deleted_count);

	/* renaming is not deleting */
	snprintf(cmd, sizeof(cmd), "rename %s Second2", second_id[0]);
	CHECK(admin_ok(cmd), "rename Second");
	dev_deleted_query(&C, 1, (const char(*)[LOBBY_ID_LEN + 1])second_id);
	CHECK(C.got_deleted && C.deleted_count == 0, "rename is not delete");
	/* fill carol up: "Second" plus 63 more makes 64 */
	for(int i = 1; i < 64; i++) {
		char filler[48];
		snprintf(filler, sizeof(filler), "player carol Filler%d", i);
		admin(filler);
	}
	o = admin("players carol");
	CHECK(json_array_get_count(json_object_get_array(o, "players")) == 64,
		  "an account holds 64 players");
	CHECK(!strcmp(admin_error("player carol One-too-many"),
				  "too many players"),
		  "but not 65");
	dev_run(&C, 150);
	CHECK(C.accounts.count == 1 && C.accounts.entries[0].player_count == 64,
		  "console gets all 64 players (%d)",
		  C.accounts.count ? C.accounts.entries[0].player_count : -1);
	snprintf(cmd, sizeof(cmd), "unlink carol %s", idC);
	CHECK(admin_ok(cmd), "admin unlink");
	dev_run(&C, 150);
	CHECK(C.accounts.count == 0, "console sees the unlink");
	CHECK(!strcmp(admin_error(cmd), "console not linked"), "unlinked twice");

	/* unlink: the account and its friends are gone from this device */
	size_t uf = net_conn_begin(&A.c, (enum proto_msg)LMSG_UNLINK);
	lobby_write_id(&A.c.out, A.accounts.entries[0].id);
	net_conn_end(&A.c, uf);
	dev_run(&A, 150);
	CHECK(A.accounts.count == 0, "unlinked");
	net_conn_close(&A.c);
	net_conn_close(&C.c);

	/* restart: links, accounts and friendships survive */
	lobby_shutdown();
	lobby_start();
	dev_open(&B, idB, secB);
	dev_run(&B, 150);
	CHECK(B.login_ok && B.accounts.count == 1
			  && B.accounts.entries[0].player_count == 1,
		  "bob's link persisted over restart");
	dev_activate(&B, 1, (const char(*)[LOBBY_ID_LEN + 1])b_id);
	dev_run(&B, 150);
	CHECK(friend_named(&B, "Alice") && friend_named(&B, "Alicia"),
		  "friendship persisted over restart (%d)", B.friends.count);
	dev_deleted_query(&B, 1, (const char(*)[LOBBY_ID_LEN + 1])c_id);
	CHECK(B.got_deleted && B.deleted_count == 1,
		  "tombstones survive a restart");

	/* deleting an account: its players go without tombstones, and so do its
	 * links and friendships */
	{
		CHECK(admin_ok("account temp") && admin_ok("friend bob temp"),
			  "temp account");
		char tmp_id[1][LOBBY_ID_LEN + 1] = {""};
		o = admin("player temp Tmp");
		if(json_object_get_string(o, "id"))
			snprintf(tmp_id[0], sizeof(tmp_id[0]), "%s",
					 json_object_get_string(o, "id"));
		static struct device G;
		dev_open(&G, "1212121212121212", "0123456789abcdef0123456789abcdef");
		dev_run(&G, 150);
		dev_link(&G, "temp");
		CHECK(G.accounts.count == 1, "temp linked");
		CHECK(admin_ok("delete-account temp"), "delete-account");
		dev_run(&G, 150);
		CHECK(G.accounts.count == 0, "the console lost the account");
		dev_deleted_query(&B, 1, (const char(*)[LOBBY_ID_LEN + 1])tmp_id);
		CHECK(B.got_deleted && B.deleted_count == 0,
			  "no tombstones for the players of a deleted account");
		o = admin("friends bob");
		bool temp_friend = false;
		JSON_Array* fl2 = json_object_get_array(o, "friends");
		for(size_t i = 0; i < json_array_get_count(fl2); i++)
			if(!strcmp(json_object_get_string(json_array_get_object(fl2, i),
											  "account"),
					   "temp"))
				temp_friend = true;
		CHECK(!temp_friend, "friendship gone");
		CHECK(!strcmp(admin_error("players temp"), "no such account"),
			  "account gone");
		CHECK(!strcmp(admin_error("delete-account temp"), "no such account"),
			  "deleted twice");
		net_conn_close(&G.c);
	}

	/* a big friends list: 5 befriended accounts with 64 players each are
	 * more than one list holds; hosting and online friends come first */
	for(int a = 0; a < 5; a++) {
		char line[64];
		snprintf(line, sizeof(line), "account big%d", a);
		admin(line);
		snprintf(line, sizeof(line), "friend bob big%d", a);
		admin(line);
		for(int p = 0; p < 64; p++) {
			snprintf(line, sizeof(line), "player big%d B%d_%d", a, a, p);
			admin(line);
		}
	}
	static struct device F;
	dev_open(&F, "ffffffffffffffff", "0123456789abcdef0123456789abcdef");
	dev_run(&F, 150);
	dev_link(&F, "big4");
	const struct lobby_profile* last = profile_named(&F, "B4_63");
	CHECK(last != NULL, "big4 linked");
	if(last) {
		char f_id[1][LOBBY_ID_LEN + 1];
		snprintf(f_id[0], sizeof(f_id[0]), "%s", last->id);
		dev_activate(&F, 1, (const char(*)[LOBBY_ID_LEN + 1])f_id);
		f = net_conn_begin(&F.c, (enum proto_msg)LMSG_HOST_START);
		lobby_write_host_start(&F.c.out, last->id, "Big World", 1,
							   PROTO_VERSION);
		net_conn_end(&F.c, f);
		dev_run(&F, 100);
	}
	dev_run(&B, 300);
	bool online_first = true;
	for(int i = 1; i < B.friends.count; i++)
		if(B.friends.entries[i].online && !B.friends.entries[i - 1].online)
			online_first = false;
	CHECK(B.friends.count == 256, "friends list holds 256 (%d)",
		  B.friends.count);
	CHECK(B.friends.count > 0 && B.friends.entries[0].hosting
			  && !strcmp(B.friends.entries[0].name, "B4_63"),
		  "the hosting friend comes first");
	CHECK(online_first, "online friends before offline ones");
	net_conn_close(&F.c);
	net_conn_close(&B.c);

	lobby_shutdown();
	remove(DATA);
	remove(CA_FILE);
	remove(CERT_FILE);
	remove(KEY_FILE);
	json_value_free(admin_answer);
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
