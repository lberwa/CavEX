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

/* Lobby service test: two simulated consoles go through login, search,
 * friend request/accept, hosting, joining through the relay (data both
 * ways), a wrong secret and a lobby restart (persistence). */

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

static void* lobby_main(void* arg) {
	(void)arg;
	struct lobby_config cfg = {.port = PORT, .data_file = DATA, .quiet = true};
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

/* ----------------------------------------------------------- a console */

struct console {
	struct net_conn c;
	const char* id;
	const char* secret;
	struct lobby_list friends, requests, search;
	bool got_friends, got_requests, got_search;
	char last_notice[96];
	uint32_t session;
	bool got_session, got_relay_open, login_ok, login_fail;
};

static void con_send(struct console* k, enum lobby_msg type) {
	(void)k;
	(void)type;
}

static bool con_open(struct console* k, const char* id, const char* secret) {
	memset(k, 0, sizeof(*k));
	k->id = id;
	k->secret = secret;
	int fd = nsock_connect("127.0.0.1", PORT);
	if(fd < 0)
		return false;
	net_conn_init(&k->c, fd, now_ms());
	return true;
}

static void con_login(struct console* k, const char* name) {
	size_t f = net_conn_begin(&k->c, (enum proto_msg)LMSG_LOGIN);
	lobby_write_login(&k->c.out, k->id, k->secret, name);
	net_conn_end(&k->c, f);
}

/* pump and process frames for up to ms milliseconds */
static void con_run(struct console* k, uint32_t ms) {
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
				case LMSG_FRIENDS:
					k->got_friends = lobby_read_list(&r, &k->friends);
					break;
				case LMSG_REQUESTS:
					k->got_requests = lobby_read_list(&r, &k->requests);
					break;
				case LMSG_SEARCH_RESULT:
					k->got_search = lobby_read_list(&r, &k->search);
					break;
				case LMSG_NOTICE:
					lobby_read_text(&r, k->last_notice, sizeof(k->last_notice));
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

static void con_text(struct console* k, enum lobby_msg type, const char* text) {
	size_t f = net_conn_begin(&k->c, (enum proto_msg)type);
	lobby_write_text(&k->c.out, text);
	net_conn_end(&k->c, f);
}

static const struct lobby_player* find_in(const struct lobby_list* l,
										  const char* id) {
	for(int i = 0; i < l->count; i++)
		if(!strcmp(l->entries[i].id, id))
			return l->entries + i;
	return NULL;
}

/* raw relay end */
static bool relay_open(struct net_conn* c, uint32_t session, enum lobby_role role,
					   const char* id, const char* secret) {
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
	(void)con_send;
	remove(DATA);
	lobby_start();

	struct console A, B;
	CHECK(con_open(&A, idA, secA) && con_open(&B, idB, secB), "connect");
	con_login(&A, "Alice");
	con_login(&B, "Bob");
	con_run(&A, 150);
	con_run(&B, 150);
	CHECK(A.login_ok && B.login_ok, "login");

	/* search */
	con_text(&A, LMSG_SEARCH, "bo");
	con_run(&A, 150);
	CHECK(A.got_search && find_in(&A.search, idB) && A.search.count == 1
			  && !A.search.entries[0].online,
		  "search finds Bob, presence hidden");

	/* request + accept */
	size_t f = net_conn_begin(&A.c, (enum proto_msg)LMSG_FRIEND_REQUEST);
	lobby_write_id(&A.c.out, idB);
	net_conn_end(&A.c, f);
	con_run(&A, 100);
	con_run(&B, 150);
	CHECK(find_in(&B.requests, idA), "Bob got Alice's request");
	CHECK(!strcmp(B.last_notice, "Friend request from Alice"),
		  "notice: '%s'", B.last_notice);

	f = net_conn_begin(&B.c, (enum proto_msg)LMSG_FRIEND_RESPOND);
	lobby_write_respond(&B.c.out, idA, true);
	net_conn_end(&B.c, f);
	con_run(&B, 150);
	con_run(&A, 150);
	const struct lobby_player* pa = find_in(&A.friends, idB);
	const struct lobby_player* pb = find_in(&B.friends, idA);
	CHECK(pa && pa->online && pb && pb->online && B.requests.count == 0,
		  "friends both ways, online");

	/* hosting */
	f = net_conn_begin(&B.c, (enum proto_msg)LMSG_HOST_START);
	lobby_write_host_start(&B.c.out, "Bob World", 1, PROTO_VERSION);
	net_conn_end(&B.c, f);
	con_run(&B, 100);
	con_run(&A, 150);
	pa = find_in(&A.friends, idB);
	CHECK(pa && pa->hosting && !strcmp(pa->world, "Bob World")
			  && pa->game_version == PROTO_VERSION,
		  "Alice sees Bob hosting");

	/* join through the relay */
	f = net_conn_begin(&A.c, (enum proto_msg)LMSG_JOIN);
	lobby_write_id(&A.c.out, idB);
	net_conn_end(&A.c, f);
	con_run(&A, 150);
	con_run(&B, 150);
	CHECK(A.got_session && B.got_relay_open && A.session == B.session,
		  "relay session handed out");

	struct net_conn ra, rb;
	CHECK(relay_open(&ra, A.session, LOBBY_ROLE_CLIENT, idA, secA)
			  && relay_open(&rb, B.session, LOBBY_ROLE_HOST, idB, secB),
		  "relay connect");
	/* the client talks right away; the lobby buffers until the host is in */
	const char* hello = "hello through the relay";
	wire_bytes(&ra.out, hello, strlen(hello));
	uint8_t buf[64];
	net_conn_pump(&ra, now_ms());
	size_t got = relay_collect(&rb, buf, strlen(hello), 2000);
	CHECK(got == strlen(hello) && !memcmp(buf, hello, got),
		  "client -> host bytes (%zu)", got);

	/* bulk host -> client (like a chunk burst) */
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

	/* closing one end closes the other */
	net_conn_close(&rb);
	start = now_ms();
	bool closed = false;
	while(!closed && now_ms() - start < 2000) {
		closed = !net_conn_pump(&ra, now_ms());
		usleep(5000);
	}
	CHECK(closed, "relay end closed with its peer");
	net_conn_close(&ra);

	/* wrong secret for an existing id */
	struct console X;
	con_open(&X, idA, "00000000000000000000000000000000");
	con_login(&X, "Mallory");
	con_run(&X, 200);
	CHECK(X.login_fail && !X.login_ok, "wrong secret rejected");
	net_conn_close(&X.c);

	/* Bob goes offline -> Alice sees it */
	net_conn_close(&B.c);
	con_run(&A, 200);
	pa = find_in(&A.friends, idB);
	CHECK(pa && !pa->online && !pa->hosting, "Bob offline");
	net_conn_close(&A.c);

	/* restart: friendship survives */
	lobby_shutdown();
	lobby_start();
	con_open(&A, idA, secA);
	con_login(&A, "Alice");
	con_run(&A, 200);
	pa = find_in(&A.friends, idB);
	CHECK(A.login_ok && pa && !strcmp(pa->name, "Bob"),
		  "friendship persisted over restart");

	/* remove the friend */
	f = net_conn_begin(&A.c, (enum proto_msg)LMSG_FRIEND_REMOVE);
	lobby_write_id(&A.c.out, idB);
	net_conn_end(&A.c, f);
	con_run(&A, 200);
	CHECK(A.friends.count == 0, "friend removed");
	net_conn_close(&A.c);

	lobby_shutdown();
	remove(DATA);
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
