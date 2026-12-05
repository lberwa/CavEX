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

/* Tests of the TLS layer: a server and a client in one process over
 * 127.0.0.1 - handshake and data, wrong name, expired certificate, the
 * clock the dates are checked against, a plain-text peer, reloading. */

/* built only as the test_tls program (the Wii build takes every .c file of
 * this directory) */
#ifdef TLS_TESTING

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "net_conn.h"
#include "net_socket.h"
#include "net_tls.h"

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

#define PORT 25593

#include "test_certs.h"

static void write_file(const char* path, const char* text) {
	FILE* f = fopen(path, "wb");
	if(f) {
		fputs(text, f);
		fclose(f);
	}
}

static int listen_fd = -1;

/* a connected pair of sockets: client end, server end */
static bool socket_pair(int* client, int* server) {
	*client = nsock_connect("127.0.0.1", PORT);
	*server = NSOCK_INVALID;
	for(int i = 0; i < 200 && *server == NSOCK_INVALID; i++) {
		*server = nsock_accept(listen_fd, NULL, 0);
		if(*server == NSOCK_INVALID)
			usleep(1000);
	}
	return *client != NSOCK_INVALID && *server != NSOCK_INVALID;
}

/* push `len` bytes from a to b through both sessions; false if either side
 * failed or it took too long */
static bool transfer(struct net_tls* a, struct net_tls* b, const uint8_t* data,
					 size_t len, uint8_t* got) {
	size_t sent = 0, received = 0;
	for(int round = 0; round < 20000 && received < len; round++) {
		if(sent < len) {
			int n = net_tls_send(a, data + sent, len - sent);
			if(n == NSOCK_CLOSED)
				return false;
			if(n > 0)
				sent += (size_t)n;
		}
		int n = net_tls_recv(b, got + received, len - received);
		if(n == NSOCK_CLOSED)
			return false;
		if(n > 0)
			received += (size_t)n;
		/* keep the other side's handshake going */
		uint8_t dummy;
		if(net_tls_recv(a, &dummy, 0) == NSOCK_CLOSED)
			return false;
		usleep(100);
	}
	return received == len;
}

/* drive both handshakes until one side fails or both are ready */
static bool handshake(struct net_tls* c, struct net_tls* s) {
	for(int round = 0; round < 5000; round++) {
		uint8_t x;
		int a = net_tls_recv(c, &x, 0);
		int b = net_tls_recv(s, &x, 0);
		if(a == NSOCK_CLOSED || b == NSOCK_CLOSED)
			return false;
		if(net_tls_ready(c) && net_tls_ready(s))
			return true;
		usleep(200);
	}
	return false;
}

static int64_t fixed_now;
static bool fixed_clock(int64_t* now) {
	*now = fixed_now;
	return true;
}

static struct net_tls_server* server;

/* one connection: the client checks for `name`; returns true if the
 * handshake went through */
static bool try_connect(const char* name, char* client_error, size_t size) {
	int cfd, sfd;
	if(!socket_pair(&cfd, &sfd))
		return false;
	struct net_tls* c = net_tls_client(cfd, name);
	struct net_tls* s = net_tls_accept(server, sfd);
	bool ok = c && s && handshake(c, s);
	if(client_error)
		snprintf(client_error, size, "%s", c ? net_tls_error(c) : "");
	net_tls_free(c);
	net_tls_free(s);
	nsock_close(cfd);
	nsock_close(sfd);
	return ok;
}

int main(void) {
	char dir[] = "test_tls_XXXXXX";
	if(!mkdtemp(dir))
		return 1;
	char ca_file[64], cert_file[64], key_file[64], old_file[64];
	snprintf(ca_file, sizeof(ca_file), "%s/ca.pem", dir);
	snprintf(cert_file, sizeof(cert_file), "%s/cert.pem", dir);
	snprintf(key_file, sizeof(key_file), "%s/key.pem", dir);
	snprintf(old_file, sizeof(old_file), "%s/old.pem", dir);
	write_file(ca_file, test_ca);
	write_file(cert_file, test_srv);
	write_file(key_file, test_srv_key);
	write_file(old_file, test_old);

	setenv("CAVEX_LOBBY_CA", ca_file, 1);
	CHECK(net_tls_init(), "init: %s", net_tls_last_error());
	char err[128] = "";
	server = net_tls_server_load(cert_file, key_file, err, sizeof(err));
	CHECK(server != NULL, "server certificate: %s", err);
	listen_fd = nsock_listen(PORT);
	CHECK(listen_fd != NSOCK_INVALID, "listen");
	if(!server || listen_fd == NSOCK_INVALID)
		return 1;

	/* handshake and data both ways, a large block too */
	{
		int cfd, sfd;
		CHECK(socket_pair(&cfd, &sfd), "connect");
		struct net_tls* c = net_tls_client(cfd, "localhost");
		struct net_tls* s = net_tls_accept(server, sfd);
		CHECK(c && s && handshake(c, s), "handshake (%s / %s)",
			  c ? net_tls_error(c) : "-", s ? net_tls_error(s) : "-");
		const char* hello = "hello through TLS";
		uint8_t got[64] = {0};
		CHECK(transfer(c, s, (const uint8_t*)hello, strlen(hello), got)
				  && !memcmp(got, hello, strlen(hello)),
			  "client -> server");
		size_t big = 300 * 1024;
		uint8_t* data = malloc(big);
		uint8_t* back = malloc(big);
		for(size_t i = 0; i < big; i++)
			data[i] = (uint8_t)(i * 7 + 3);
		CHECK(transfer(s, c, data, big, back) && !memcmp(data, back, big),
			  "server -> client, %zu bytes", big);
		free(data);
		free(back);

		/* like net_conn: while a send is blocked, more data is queued, so
		 * the retry offers a longer buffer that starts with the same bytes.
		 * Nothing may get lost or skipped. */
		size_t total = 8u * 1024u * 1024u;
		uint8_t* stream = malloc(total);
		uint8_t* recv_buf = malloc(total);
		for(size_t i = 0; i < total; i++)
			stream[i] = (uint8_t)(i * 13 + 5 + (i >> 11));
		size_t queued = 1000, sent = 0, received = 0;
		bool blocked = false, failed = false;
		for(int round = 0; round < 200000 && received < total && !failed;
			round++) {
			if(sent < queued) {
				int n = net_tls_send(s, stream + sent, queued - sent);
				if(n > 0)
					sent += (size_t)n;
				else if(n == NSOCK_WOULD_BLOCK)
					blocked = true;
				else
					failed = true;
			}
			if(queued < total)
				queued = queued + 7000 < total ? queued + 7000 : total;
			if(blocked) { /* the reader starts once the writer got stuck */
				int n = net_tls_recv(c, recv_buf + received, total - received);
				if(n > 0)
					received += (size_t)n;
				else if(n == NSOCK_CLOSED)
					failed = true;
			}
		}
		CHECK(blocked, "the writer got blocked at least once");
		CHECK(!failed && received == total && sent == total
				  && !memcmp(stream, recv_buf, total),
			  "blocked sends retried with more data: %zu/%zu bytes intact",
			  received, total);
		free(stream);
		free(recv_buf);

		net_tls_free(c);
		net_tls_free(s);
		nsock_close(cfd);
		nsock_close(sfd);
	}

	{
		/* net_conn gives up on a session and closes the socket at once.
		 * Its number may then go to another thread's new socket before
		 * net_conn_close: no TLS alert may be written there. */
		int cfd, sfd;
		CHECK(socket_pair(&cfd, &sfd), "connect for the close test");
		struct net_conn nc;
		net_conn_init(&nc, cfd, 0);
		nc.keepalive = false;
		nc.tls = net_tls_client(cfd, "localhost");
		struct net_tls* s = net_tls_accept(server, sfd);
		bool up = false;
		for(int i = 0; i < 5000 && !up; i++) {
			uint8_t x;
			net_conn_pump(&nc, 0);
			net_tls_recv(s, &x, 0);
			up = net_tls_ready(nc.tls) && net_tls_ready(s);
			usleep(200);
		}
		CHECK(up, "handshake through net_conn");
		/* the peer stays silent: net_conn gives up (timeout) */
		CHECK(!net_conn_pump(&nc, NET_CONN_TIMEOUT_MS + 1), "timed out");
		/* a new connection gets the lowest free number: the old one */
		int ofd, opeer;
		CHECK(socket_pair(&ofd, &opeer) && ofd == cfd,
			  "new socket reuses the number (%d, %d)", ofd, cfd);
		net_conn_close(&nc);
		uint8_t junk[64];
		int leaked = 0;
		for(int i = 0; i < 50; i++) {
			int n = nsock_recv(opeer, junk, sizeof(junk));
			if(n > 0)
				leaked += n;
			usleep(1000);
		}
		CHECK(leaked == 0, "no TLS alert sent into the new connection (%d bytes)",
			  leaked);
		nsock_close(ofd);
		nsock_close(opeer);
		net_tls_free(s);
		nsock_close(sfd);
	}

	/* the certificate is for "localhost", not for another server */
	CHECK(!try_connect("cavexplorer.duckdns.org", err, sizeof(err)),
		  "wrong name refused");
	CHECK(strstr(err, "server") != NULL, "wrong name message: '%s'", err);

	/* an expired certificate: refused with the real time */
	net_tls_server_free(server);
	server = net_tls_server_load(old_file, key_file, err, sizeof(err));
	CHECK(server != NULL, "old certificate loads: %s", err);
	CHECK(!try_connect("localhost", err, sizeof(err)), "expired refused");
	CHECK(strstr(err, "expired") != NULL || strstr(err, "time") != NULL,
		  "expired message: '%s'", err);

	/* the dates are checked against our clock, not the device's: in June
	 * 2000 the old certificate is valid, the new one not yet */
	fixed_now = 960000000; /* 2000-06-03 */
	net_tls_set_clock(fixed_clock);
	CHECK(try_connect("localhost", err, sizeof(err)),
		  "old certificate valid in 2000: '%s'", err);
	net_tls_server_free(server);
	server = net_tls_server_load(cert_file, key_file, err, sizeof(err));
	CHECK(!try_connect("localhost", err, sizeof(err)),
		  "new certificate not yet valid in 2000");
	net_tls_set_clock(NULL);
	CHECK(try_connect("localhost", err, sizeof(err)),
		  "and valid again with the real time: '%s'", err);

	/* an old game speaking plain text */
	{
		int cfd, sfd;
		socket_pair(&cfd, &sfd);
		struct net_tls* s = net_tls_accept(server, sfd);
		const uint8_t frame[] = {0, 0, 0, 3, 64, 0, 3};
		nsock_send(cfd, frame, sizeof(frame));
		uint8_t x;
		int r = 0;
		for(int i = 0; i < 200 && r != NSOCK_CLOSED; i++) {
			r = net_tls_recv(s, &x, 1);
			usleep(1000);
		}
		CHECK(r == NSOCK_CLOSED && net_tls_plaintext(s),
			  "plain text recognised");
		net_tls_free(s);
		nsock_close(cfd);
		nsock_close(sfd);
	}

	/* renewal: a changed file is loaded again */
	sleep(1); /* a newer modification time */
	write_file(cert_file, test_srv);
	CHECK(net_tls_server_reload(server, false), "changed file reloaded");
	CHECK(!net_tls_server_reload(server, false), "unchanged: no reload");
	CHECK(try_connect("localhost", err, sizeof(err)),
		  "works after the reload: '%s'", err);

	net_tls_server_free(server);
	nsock_close(listen_fd);
	remove(ca_file);
	remove(cert_file);
	remove(key_file);
	remove(old_file);
	rmdir(dir);
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}

#endif /* TLS_TESTING */
