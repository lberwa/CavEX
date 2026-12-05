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

/* test certificates (made with openssl): a test CA, a server certificate
 * for "localhost" valid 2025-2120, and the same name valid 2000-2001; the
 * CA is valid from 1990 */
static const char test_ca[] =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBiDCCAS2gAwIBAgIUZw1BKuURM2Zppkj7qm5s9REBnBEwCgYIKoZIzj0EAwIw\n"
	"GDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTAgFw05MDAxMDEwMDAwMDBaGA8yMTIw\n"
	"MDEwMTAwMDAwMFowGDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTBZMBMGByqGSM49\n"
	"AgEGCCqGSM49AwEHA0IABNwe6xM+KycuWWWZh+rVoRi2k93Z1/I59LDmEBp7gG2U\n"
	"cWlEBNBa9IkkNzZIJO6oc6c6a1qWkfVzGouLg9uZlmujUzBRMB0GA1UdDgQWBBTF\n"
	"aQGZCYr1VKPmhfJqvuYQsn0DDzAfBgNVHSMEGDAWgBTFaQGZCYr1VKPmhfJqvuYQ\n"
	"sn0DDzAPBgNVHRMBAf8EBTADAQH/MAoGCCqGSM49BAMCA0kAMEYCIQDhyXc2ZVIU\n"
	"+LbcGugjgjQDwk7zSuiZw87KTufjJfh7cgIhALNshUNCOOxQszQstxxKm8FHniv4\n"
	"N+49r3dK4fbDmoef\n"
	"-----END CERTIFICATE-----\n";

static const char test_srv[] =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBuDCCAV2gAwIBAgIUPvds4J4dCuNfsknEtjwTaAHNjWUwCgYIKoZIzj0EAwIw\n"
	"GDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTAgFw0yNTAxMDEwMDAwMDBaGA8yMTIw\n"
	"MDEwMTAwMDAwMFowFDESMBAGA1UEAwwJbG9jYWxob3N0MFkwEwYHKoZIzj0CAQYI\n"
	"KoZIzj0DAQcDQgAEcLIywxmM93ENGvJNpWyBochFPgZNdkIfw+diDOFwwsOQ+08X\n"
	"jZZ42G43n3DDFOXqUMSXoW3ilYA6JikeOphksKOBhjCBgzAUBgNVHREEDTALggls\n"
	"b2NhbGhvc3QwCQYDVR0TBAIwADALBgNVHQ8EBAMCB4AwEwYDVR0lBAwwCgYIKwYB\n"
	"BQUHAwEwHQYDVR0OBBYEFF0yLF2YLfnFl/xRr3dmv5AaVFd4MB8GA1UdIwQYMBaA\n"
	"FMVpAZkJivVUo+aF8mq+5hCyfQMPMAoGCCqGSM49BAMCA0kAMEYCIQD+B/pnZgUr\n"
	"hw461mq6Lz53rDk/nBEcSyeJP6knb4RihgIhAPmpPIkvSXvNSHDMxtCEmnoIlkWE\n"
	"5i9dniKGkwrUsD6E\n"
	"-----END CERTIFICATE-----\n";

static const char test_srv_key[] =
	"-----BEGIN EC PRIVATE KEY-----\n"
	"MHcCAQEEIJbvNcvG6yrvAXxW1k/wGgZF9n2xrxt4k07eviQOJpFCoAoGCCqGSM49\n"
	"AwEHoUQDQgAEcLIywxmM93ENGvJNpWyBochFPgZNdkIfw+diDOFwwsOQ+08XjZZ4\n"
	"2G43n3DDFOXqUMSXoW3ilYA6JikeOphksA==\n"
	"-----END EC PRIVATE KEY-----\n";

static const char test_old[] =
	"-----BEGIN CERTIFICATE-----\n"
	"MIIBtTCCAVugAwIBAgIUPvds4J4dCuNfsknEtjwTaAHNjWYwCgYIKoZIzj0EAwIw\n"
	"GDEWMBQGA1UEAwwNQ2F2RVggVGVzdCBDQTAeFw0wMDAxMDEwMDAwMDBaFw0wMTAx\n"
	"MDEwMDAwMDBaMBQxEjAQBgNVBAMMCWxvY2FsaG9zdDBZMBMGByqGSM49AgEGCCqG\n"
	"SM49AwEHA0IABHCyMsMZjPdxDRryTaVsgaHIRT4GTXZCH8PnYgzhcMLDkPtPF42W\n"
	"eNhuN59wwxTl6lDEl6Ft4pWAOiYpHjqYZLCjgYYwgYMwFAYDVR0RBA0wC4IJbG9j\n"
	"YWxob3N0MAkGA1UdEwQCMAAwCwYDVR0PBAQDAgeAMBMGA1UdJQQMMAoGCCsGAQUF\n"
	"BwMBMB0GA1UdDgQWBBRdMixdmC35xZf8Ua93Zr+QGlRXeDAfBgNVHSMEGDAWgBTF\n"
	"aQGZCYr1VKPmhfJqvuYQsn0DDzAKBggqhkjOPQQDAgNIADBFAiBH5PtaQCv5O9fO\n"
	"bahFmVcFN4AMjFiZylZe+SOruqQHVgIhAJ+XO+hU0XhtAvqL1LSM6jt3VPgMKVty\n"
	"dA6bCgy20oqJ\n"
	"-----END CERTIFICATE-----\n";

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
		net_tls_free(c);
		net_tls_free(s);
		nsock_close(cfd);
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
