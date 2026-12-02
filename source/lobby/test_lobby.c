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

/* Lobby service test: accounts and players made through admin commands,
 * two devices link accounts by code, activate players, see each other
 * online and hosting, join through the relay (data both ways), a stranger
 * is refused, unlink, wrong secret, and a restart (persistence). */

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../network/lobby_proto.h"
#include "../network/net_conn.h"
#include "../network/net_socket.h"
#include "../network/protocol.h"
#include "lobby_server.h"

#define PORT 25591
#define DATA "test_lobby.json"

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
static int admin_pipe[2];

static void* lobby_main(void* arg) {
	(void)arg;
	/* LOBBY_VERBOSE=1 shows the lobby's log */
	struct lobby_config cfg = {.port = PORT,
							   .data_file = DATA,
							   .quiet = !getenv("LOBBY_VERBOSE"),
							   .admin_fd = admin_pipe[0]};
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

static void admin(const char* line) {
	char buf[128];
	int n = snprintf(buf, sizeof(buf), "%s\n", line);
	if(write(admin_pipe[1], buf, (size_t)n) != n)
		printf("admin write failed\n");
	usleep(30 * 1000);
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
};

static bool dev_open(struct device* k, const char* id, const char* secret) {
	memset(k, 0, sizeof(*k));
	k->id = id;
	k->secret = secret;
	int fd = nsock_connect("127.0.0.1", PORT);
	if(fd < 0)
		return false;
	net_conn_init(&k->c, fd, now_ms());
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
			switch(type) {
				case LMSG_LOGIN_OK: k->login_ok = true; break;
				case LMSG_LOGIN_FAIL: k->login_fail = true; break;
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

static void dev_join(struct device* k, const char* me, const char* host) {
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_JOIN);
	lobby_write_join(&k->c.out, me, host);
	net_conn_end(&k->c, f);
}

/* link this device to an account through a fresh code */
static void dev_link(struct device* k, const char* account) {
	k->code[0] = 0;
	dev_empty(k, LMSG_LINK_START);
	dev_run(k, 100);
	char cmd[64];
	snprintf(cmd, sizeof(cmd), "link %s %s", k->code, account);
	admin(cmd);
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
	c->keepalive = false; /* raw stream: no PING frames from us */
	size_t f = net_conn_begin(c, (enum proto_msg)LMSG_RELAY_ATTACH);
	lobby_write_attach(&c->out, session, role, id, secret);
	net_conn_end(c, f);
	return true;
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
	if(pipe(admin_pipe)) {
		printf("pipe failed\n");
		return 1;
	}
	lobby_start();

	/* the site creates accounts, players and a friendship */
	admin("account alice");
	admin("account bob");
	admin("account carol");
	admin("player alice Alice");
	admin("player alice Alicia");
	admin("player bob Bob");
	admin("player carol Carl");
	admin("friend alice bob");

	struct device A, B, C;
	CHECK(dev_open(&A, idA, secA) && dev_open(&B, idB, secB)
			  && dev_open(&C, idC, secC),
		  "connect");
	dev_run(&A, 150);
	dev_run(&B, 150);
	dev_run(&C, 150);
	CHECK(A.login_ok && B.login_ok && C.login_ok, "login");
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

	/* a stranger may not join */
	dev_join(&C, carl->id, bob->id);
	dev_run(&C, 150);
	CHECK(!strcmp(C.join_fail, "Not a friend"), "stranger refused: '%s'",
		  C.join_fail);

	/* join through the relay */
	dev_join(&A, alice->id, bob->id);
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
	net_conn_pump(&ra, now_ms());
	size_t got = relay_collect(&rb, buf, strlen(hello), 2000);
	CHECK(got == strlen(hello) && !memcmp(buf, hello, got),
		  "client -> host bytes (%zu)", got);

	size_t big = 600 * 1024;
	uint8_t* data = malloc(big);
	uint8_t* recv_buf = malloc(big);
	for(size_t i = 0; i < big; i++)
		data[i] = (uint8_t)(i * 31 + 7);
	wire_bytes(&rb.out, data, big);
	got = 0;
	uint32_t start = now_ms();
	while(got < big && now_ms() - start < 5000) {
		net_conn_pump(&rb, now_ms());
		got += relay_collect(&ra, recv_buf + got, big - got, 20);
	}
	CHECK(got == big && !memcmp(recv_buf, data, big),
		  "host -> client bulk %zu/%zu bytes", got, big);
	free(data);
	free(recv_buf);

	net_conn_close(&rb);
	start = now_ms();
	bool closed = false;
	while(!closed && now_ms() - start < 2000) {
		closed = !net_conn_pump(&ra, now_ms());
		usleep(5000);
	}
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
	net_conn_close(&B.c);

	lobby_shutdown();
	remove(DATA);
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
